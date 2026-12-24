// SPDX-License-Identifier: GPL-2.0-or-later
//
// External subtitle files given by URL. See external_subs.h.
#include "external_subs.h"

#include <algorithm>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
}

#include "log.h"

namespace maml {
namespace {

constexpr const char *TAG = "subs";

int interrupt_cb(void *opaque)
{
  auto *abort = static_cast<const std::atomic<bool> *>(opaque);
  return abort && abort->load() ? 1 : 0;
}

std::string lavf_error(int r)
{
  char e[AV_ERROR_MAX_STRING_SIZE];
  av_strerror(r, e, sizeof(e));
  return e;
}

// The demuxer for a known extension when the caller gave no format: the
// content probe of the srt and webvtt demuxers is reliable, but a .sup
// served as application/octet-stream with a query string after the
// extension is found faster this way.
std::string format_from_url(const std::string &url)
{
  std::string path = url.substr(0, url.find_first_of("?#"));
  size_t dot = path.rfind('.');
  if (dot == std::string::npos)
    return std::string();
  std::string ext = path.substr(dot + 1);
  for (char &c : ext)
    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  if (ext == "srt" || ext == "subrip")
    return "srt";
  if (ext == "vtt" || ext == "webvtt")
    return "webvtt";
  if (ext == "ass" || ext == "ssa")
    return "ass";
  if (ext == "sup")
    return "sup";
  return std::string();
}

}  // namespace

bool parse_external_subtitles(const JsonValue *value, std::vector<ExternalSubtitleSpec> &out, std::string *error)
{
  out.clear();
  if (!value || value->type == JsonValue::Type::Null)
    return true;
  if (value->type != JsonValue::Type::Array) {
    if (error)
      *error = "option \"external_subtitles\" must be an array of objects";
    return false;
  }
  for (const JsonValue &e : value->arr) {
    const JsonValue *url = e.is_object() ? e.get("url") : nullptr;
    if (!url || url->type != JsonValue::Type::String || url->s.empty()) {
      if (error)
        *error = "each \"external_subtitles\" entry needs a \"url\" string";
      return false;
    }
    ExternalSubtitleSpec s;
    s.url = url->s;
    s.language = e.get_string("language", "");
    s.title = e.get_string("title", "");
    s.format = e.get_string("format", "");
    s.forced = e.get_bool("forced", false);
    s.is_default = e.get_bool("default", false);
    s.hearing_impaired = e.get_bool("hearing_impaired", false);
    out.push_back(std::move(s));
  }
  return true;
}

ExternalSubtitleTrack::~ExternalSubtitleTrack()
{
  stop();
  clear();
}

void ExternalSubtitleTrack::clear()
{
  for (Pkt &p : packets_)
    av_packet_free(&p.pkt);
  packets_.clear();
  avcodec_parameters_free(&par_);
  ass_header_.clear();
}

int ExternalSubtitleTrack::load(const ExternalSubtitleSpec &spec, const std::string &http_headers, int timeout_ms,
                                int64_t media_offset_us, const std::atomic<bool> *abort)
{
  stop();
  clear();
  spec_ = spec;
  offset_us_ = media_offset_us;

  AVFormatContext *fmt = avformat_alloc_context();
  if (!fmt)
    return MAML_ERR_NOMEM;
  fmt->interrupt_callback.callback = interrupt_cb;
  fmt->interrupt_callback.opaque = const_cast<std::atomic<bool> *>(abort);

  AVDictionary *opts = nullptr;
  bool net = spec.url.compare(0, 7, "http://") == 0 || spec.url.compare(0, 8, "https://") == 0;
  if (net) {
    if (!http_headers.empty())
      av_dict_set(&opts, "headers", http_headers.c_str(), 0);
    av_dict_set_int(&opts, "rw_timeout", static_cast<int64_t>(timeout_ms) * 1000, 0);
    av_dict_set(&opts, "reconnect", "1", 0);
  }
  std::string fname = spec.format.empty() ? format_from_url(spec.url) : spec.format;
  const AVInputFormat *ifmt = fname.empty() ? nullptr : av_find_input_format(fname.c_str());
  if (!fname.empty() && !ifmt)
    MAML_LOGW(TAG, "external subtitles: no demuxer \"%s\"; probing", fname.c_str());

  std::string url_log = redact_url(spec.url);
  int r = avformat_open_input(&fmt, spec.url.c_str(), ifmt, &opts);
  av_dict_free(&opts);
  if (r < 0) {
    MAML_LOGW(TAG, "external subtitles %s: cannot open: %s", url_log.c_str(), lavf_error(r).c_str());
    return MAML_ERR_IO;  // fmt is freed by avformat_open_input on failure
  }

  int index = av_find_best_stream(fmt, AVMEDIA_TYPE_SUBTITLE, -1, -1, nullptr, 0);
  if (index < 0) {
    MAML_LOGW(TAG, "external subtitles %s: no subtitle stream (%s)", url_log.c_str(), fmt->iformat->name);
    avformat_close_input(&fmt);
    return MAML_ERR_UNSUPPORTED;
  }
  AVStream *st = fmt->streams[index];
  par_ = avcodec_parameters_alloc();
  avcodec_parameters_copy(par_, st->codecpar);
  time_base_ = st->time_base;
  const AVCodecDescriptor *d = avcodec_descriptor_get(par_->codec_id);
  bitmap_ = d && (d->props & AV_CODEC_PROP_BITMAP_SUB);
  if ((par_->codec_id == AV_CODEC_ID_ASS || par_->codec_id == AV_CODEC_ID_SSA) && par_->extradata_size > 0)
    ass_header_.assign(reinterpret_cast<const char *>(par_->extradata), static_cast<size_t>(par_->extradata_size));

  AVPacket *pkt = av_packet_alloc();
  while ((r = av_read_frame(fmt, pkt)) >= 0) {
    if (pkt->stream_index == index && pkt->pts != AV_NOPTS_VALUE) {
      Pkt p;
      p.pkt = av_packet_clone(pkt);
      p.pts_us = av_rescale_q(pkt->pts, time_base_, AVRational{1, 1000000});
      p.duration_us = pkt->duration > 0 ? av_rescale_q(pkt->duration, time_base_, AVRational{1, 1000000}) : 0;
      if (p.pkt)
        packets_.push_back(p);
    }
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  bool aborted = abort && abort->load();
  std::string fmt_name = fmt->iformat->name;
  avformat_close_input(&fmt);
  if (aborted || (r != AVERROR_EOF && packets_.empty())) {
    MAML_LOGW(TAG, "external subtitles %s: read failed: %s", url_log.c_str(), aborted ? "aborted" : lavf_error(r).c_str());
    clear();
    return MAML_ERR_IO;
  }
  // Text cues are sorted by start (the text demuxers do it already). A
  // bitmap file stays in stream order: the segments of a PGS display set
  // must reach the decoder in the order they were written, and their own
  // timestamps need not rise.
  if (!bitmap_)
    std::stable_sort(packets_.begin(), packets_.end(), [](const Pkt &a, const Pkt &b) { return a.pts_us < b.pts_us; });
  MAML_LOGI(TAG, "external subtitles %s: %s, %s, %zu packets", url_log.c_str(), fmt_name.c_str(),
            avcodec_get_name(par_->codec_id), packets_.size());
  return kOk;
}

TrackInfo ExternalSubtitleTrack::info(int index) const
{
  TrackInfo t;
  t.index = index;
  t.type = AVMEDIA_TYPE_SUBTITLE;
  t.codec = par_ ? avcodec_get_name(par_->codec_id) : "";
  t.language = spec_.language;
  t.title = spec_.title;
  t.bitmap = bitmap_;
  t.is_default = spec_.is_default;
  t.forced = spec_.forced;
  t.hearing_impaired = spec_.hearing_impaired;
  return t;
}

int ExternalSubtitleTrack::start(int64_t pos_us, int video_width, int video_height, const ModuleContext &ctx)
{
  stop();
  if (!par_)
    return MAML_ERR_STATE;
  SubtitleParams sp;
  sp.stream_index = -1;
  sp.codecpar = par_;
  sp.time_base = time_base_;
  sp.video_width = video_width;
  sp.video_height = video_height;
  dec_ = create_subtitle_dec();
  int r = dec_->open(sp, ctx);
  if (r != kOk) {
    dec_->close();
    dec_.reset();
    return r;
  }
  seek(pos_us);
  return kOk;
}

void ExternalSubtitleTrack::seek(int64_t pos_media_us)
{
  pending_.clear();
  if (dec_)
    dec_->flush();
  int64_t pos = pos_media_us - offset_us_;
  bool pgs = par_ && par_->codec_id == AV_CODEC_ID_HDMV_PGS_SUBTITLE;
  // A packet a decode may start from: for PGS a presentation composition
  // segment (type 0x16) begins a display set; any packet otherwise.
  auto starts_set = [&](size_t i) {
    return !pgs || (packets_[i].pkt->size > 0 && packets_[i].pkt->data[0] == 0x16);
  };
  next_ = 0;
  while (next_ < packets_.size() && !(packets_[next_].pts_us > pos && starts_set(next_)))
    next_++;
  if (next_ == 0)
    return;
  if (bitmap_) {
    // Bitmap state builds up over a display set (over an epoch for PGS):
    // decode again from the last display set that began at or before the
    // position.
    size_t from = next_ - 1;
    while (from > 0 && !starts_set(from))
      from--;
    for (size_t i = from; i < next_; i++)
      pending_.push_back(i);
    return;
  }
  // Text: every cue before the position that is still on screen (a cue
  // without an end lasts until the next, so only the last such one).
  for (size_t i = 0; i < next_; i++) {
    const Pkt &p = packets_[i];
    if (p.duration_us > 0 ? p.pts_us + p.duration_us > pos : i + 1 == next_)
      pending_.push_back(i);
  }
}

void ExternalSubtitleTrack::decode_one(size_t i, std::vector<SubtitleCue> &out)
{
  const Pkt &p = packets_[i];
  Packet pk;
  pk.pkt = p.pkt;
  pk.pts_us = p.pts_us;
  pk.dts_us = p.pts_us;
  pk.duration_us = p.duration_us;
  size_t first = out.size();
  dec_->decode(pk, out);
  for (size_t k = first; k < out.size(); k++) {
    if (out[k].start_us != kNoPts)
      out[k].start_us += offset_us_;
    if (out[k].end_us != kNoPts)
      out[k].end_us += offset_us_;
  }
}

void ExternalSubtitleTrack::pump(int64_t until_media_us, std::vector<SubtitleCue> &out)
{
  if (!dec_)
    return;
  for (size_t i : pending_)
    decode_one(i, out);
  pending_.clear();
  int64_t until = until_media_us - offset_us_;
  while (next_ < packets_.size() && packets_[next_].pts_us <= until)
    decode_one(next_++, out);
}

void ExternalSubtitleTrack::stop()
{
  if (dec_) {
    dec_->close();
    dec_.reset();
  }
  pending_.clear();
  next_ = 0;
}

}  // namespace maml
