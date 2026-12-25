// SPDX-License-Identifier: GPL-2.0-or-later
//
// Demux for libmoonfin_aml. The header-only open, the DTS probe and the seek
// on the video stream follow earlier test programs
// (measurements on the box, measured on the box).
#include "demuxer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/pixdesc.h>
}

#include "log.h"

namespace maml {

static const char *TAG = "demux";

// av_err2str is a C compound literal; C++ needs a real buffer.
static std::string averr(int r)
{
  char b[AV_ERROR_MAX_STRING_SIZE] = {0};
  av_strerror(r, b, sizeof(b));
  return b;
}

bool is_network_url(const std::string &url)
{
  static const char *const kSchemes[] = {"http://", "https://", "tcp://", "tls://"};
  for (const char *s : kSchemes)
    if (url.compare(0, strlen(s), s) == 0)
      return true;
  return false;
}

DvConfig dv_config_from(const AVCodecParameters *cp)
{
  DvConfig dv;
  const AVPacketSideData *sd =
      av_packet_side_data_get(cp->coded_side_data, cp->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF);
  if (!sd || sd->size < sizeof(AVDOVIDecoderConfigurationRecord))
    return dv;
  const auto *d = reinterpret_cast<const AVDOVIDecoderConfigurationRecord *>(sd->data);
  dv.present = true;
  dv.version_major = d->dv_version_major;
  dv.version_minor = d->dv_version_minor;
  dv.profile = d->dv_profile;
  dv.level = d->dv_level;
  dv.rpu_present = d->rpu_present_flag;
  dv.el_present = d->el_present_flag;
  dv.bl_present = d->bl_present_flag;
  dv.bl_compat_id = d->dv_bl_signal_compatibility_id;
  return dv;
}

HdrType hdr_type_from(const AVCodecParameters *cp, const DvConfig &dv)
{
  if (dv.present && dv.profile > 0)
    return HdrType::DolbyVision;
  if (cp->color_trc == AVCOL_TRC_SMPTE2084)
    return HdrType::Hdr10;
  if (cp->color_trc == AVCOL_TRC_ARIB_STD_B67)
    return HdrType::Hlg;
  return HdrType::Sdr;
}

AVRational snap_frame_rate(AVRational r)
{
  if (r.num <= 0 || r.den <= 0)
    return r;
  // An average rate computed from millisecond timestamps (MP4 written from
  // a Matroska source: 28800/1201 for 23.976) is snapped to the nearest
  // broadcast rate when within 0.05 %. 23.976 and 24 are 0.1 % apart, so
  // they stay apart.
  static const AVRational kRates[] = {{24000, 1001}, {24, 1},     {25, 1},  {30000, 1001}, {30, 1},
                                      {48, 1},       {50, 1},     {60000, 1001}, {60, 1}, {100, 1},
                                      {120000, 1001}, {120, 1}};
  double v = av_q2d(r);
  AVRational best = r;
  double best_err = 0.0005;
  for (AVRational s : kRates) {
    double err = std::fabs(v / av_q2d(s) - 1.0);
    if (err < best_err) {
      best_err = err;
      best = s;
    }
  }
  return best;
}

static void video_profile_depth(const AVCodecParameters *cp, std::string *name, int *depth_out);

// ---- live sources
// A stream goes on when its next packet is at most this much later.
static constexpr int64_t kGapUs = 1000000;
// Streams of one source are never further apart than this in the connection.
static constexpr int64_t kNearUs = 3000000;
static constexpr int64_t kNearNewUs = 10000000;  // for a stream's first packet from the new source
static constexpr int kFormatTries = 50;

Demuxer::Demuxer() = default;

Demuxer::~Demuxer()
{
  close();
}

int Demuxer::interrupt_cb(void *opaque)
{
  auto *d = static_cast<Demuxer *>(opaque);
  if (d->abort_.load())
    return 1;
  int64_t dl = d->deadline_mono_us_.load();
  return dl && mono_us() > dl ? 1 : 0;
}

int Demuxer::open(const Config &cfg)
{
  close();
  std::string url = cfg.url;
  if (url.compare(0, 7, "file://") == 0)
    url = url.substr(7);
  network_ = is_network_url(url);
  timeout_ms_ = cfg.network_timeout_ms;

  fmt_ = avformat_alloc_context();
  if (!fmt_)
    return MAML_ERR_NOMEM;
  fmt_->interrupt_callback.callback = &Demuxer::interrupt_cb;
  fmt_->interrupt_callback.opaque = this;

  AVDictionary *opts = nullptr;
  if (network_) {
    std::string hdr = headers_to_http(cfg.headers);
    if (!hdr.empty())
      av_dict_set(&opts, "headers", hdr.c_str(), 0);
    if (!cfg.user_agent.empty())
      av_dict_set(&opts, "user_agent", cfg.user_agent.c_str(), 0);
    av_dict_set(&opts, "reconnect", "1", 0);
    av_dict_set(&opts, "reconnect_streamed", "1", 0);
    av_dict_set(&opts, "reconnect_on_network_error", "1", 0);
    av_dict_set(&opts, "reconnect_delay_max", "4", 0);
    av_dict_set_int(&opts, "rw_timeout", static_cast<int64_t>(timeout_ms_) * 1000, 0);
    MAML_LOGI(TAG, "open %s (headers: %s)", redact_url(url).c_str(),
              cfg.headers.empty() ? "none" : headers_for_log(cfg.headers).c_str());
  } else {
    MAML_LOGI(TAG, "open %s", url.c_str());
  }

  int64_t t0 = mono_us();
  deadline_mono_us_ = t0 + patience_us();
  int r = avformat_open_input(&fmt_, url.c_str(), nullptr, &opts);
  av_dict_free(&opts);
  deadline_mono_us_ = 0;
  if (r < 0) {
    bool aborted = abort_.load();
    MAML_LOGE(TAG, "avformat_open_input: %s", averr(r).c_str());
    fmt_ = nullptr;  // avformat_open_input frees it on failure
    return aborted ? MAML_ERR_STATE : r == AVERROR_EXIT ? MAML_ERR_TIMEOUT : MAML_ERR_IO;
  }
  MAML_LOGI(TAG, "header read in %.0f ms: %s, %u streams", (mono_us() - t0) / 1000.0, fmt_->iformat->name,
            fmt_->nb_streams);

  // The video stream: the best one that is not cover art.
  video_index_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (video_index_ >= 0 && (fmt_->streams[video_index_]->disposition & AV_DISPOSITION_ATTACHED_PIC))
    video_index_ = -1;
  if (video_index_ < 0) {
    for (unsigned i = 0; i < fmt_->nb_streams; i++) {
      AVStream *st = fmt_->streams[i];
      if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !(st->disposition & AV_DISPOSITION_ATTACHED_PIC)) {
        video_index_ = static_cast<int>(i);
        break;
      }
    }
  }

  if (needs_video_probe()) {
    MAML_LOGI(TAG, "header lacks the video parameters; probing (subtitles discarded, 3 s window)");
    r = probe(-2, 3 * AV_TIME_BASE);
    if (r != kOk)
      return r;
    if (video_index_ < 0)
      video_index_ = av_find_best_stream(fmt_, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  }

  start_us_ = fmt_->start_time != AV_NOPTS_VALUE ? fmt_->start_time : 0;
  build_tracks();
  live_ = fmt_->iformat->flags & AVFMT_TS_DISCONT;
  known_streams_ = fmt_->nb_streams;
  live_video_ = video_info();

  bool any_audio = false;
  for (const TrackInfo &t : tracks_)
    any_audio = any_audio || t.type == AVMEDIA_TYPE_AUDIO;
  if (video_index_ < 0 && !any_audio) {
    MAML_LOGE(TAG, "no video or audio stream");
    return MAML_ERR_UNSUPPORTED;
  }
  select(default_audio_index(), -1);
  return kOk;
}

void Demuxer::close()
{
  if (fmt_)
    avformat_close_input(&fmt_);
  fmt_ = nullptr;
  video_index_ = audio_sel_ = sub_sel_ = -1;
  tracks_.clear();
  start_us_ = 0;
  probed_ = false;
  live_ = false;
  known_streams_ = 0;
  live_streams_.clear();
  offset_us_ = 0;
  newest_us_ = end_us_ = kNoPts;
  live_video_ = VideoInfo();
}

bool Demuxer::needs_video_probe() const
{
  if (video_index_ < 0) {
    // Some containers (MPEG-TS) announce streams only once packets are read.
    return fmt_->nb_streams == 0 || (fmt_->ctx_flags & AVFMTCTX_NOHEADER);
  }
  const AVStream *st = fmt_->streams[video_index_];
  const AVCodecParameters *cp = st->codecpar;
  bool need_extradata = cp->codec_id == AV_CODEC_ID_HEVC || cp->codec_id == AV_CODEC_ID_H264 ||
                        cp->codec_id == AV_CODEC_ID_VC1;
  if (need_extradata && cp->extradata_size == 0)
    return true;
  if (!st->avg_frame_rate.num && !st->r_frame_rate.num)
    return true;
  return cp->width == 0 || cp->height == 0;
}

// keep_audio: -2 keeps every audio and video stream (video probe), >= 0
// keeps only that audio stream. Subtitle and data streams are always
// discarded so the probe does not wait for a packet of every PGS track.
int Demuxer::probe(int keep_audio, int64_t analyze_us)
{
  for (unsigned i = 0; i < fmt_->nb_streams; i++) {
    AVMediaType t = fmt_->streams[i]->codecpar->codec_type;
    bool keep = keep_audio == -2 ? (t == AVMEDIA_TYPE_VIDEO || t == AVMEDIA_TYPE_AUDIO)
                                 : static_cast<int>(i) == keep_audio;
    fmt_->streams[i]->discard = keep ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  }
  fmt_->max_analyze_duration = analyze_us;
  int64_t t0 = mono_us();
  deadline_mono_us_ = t0 + patience_us();
  int r = avformat_find_stream_info(fmt_, nullptr);
  deadline_mono_us_ = 0;
  MAML_LOGI(TAG, "probe: %s in %.0f ms", r < 0 ? averr(r).c_str() : "ok", (mono_us() - t0) / 1000.0);
  probed_ = true;
  if (abort_.load())
    return MAML_ERR_STATE;
  // A failed probe still leaves what the header gave; playback decides.
  return kOk;
}

int Demuxer::ensure_audio_profile(int audio_index)
{
  AVStream *st = stream(audio_index);
  if (!st || st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO)
    return MAML_ERR_INVALID;
  if (st->codecpar->codec_id != AV_CODEC_ID_DTS || st->codecpar->profile != AV_PROFILE_UNKNOWN)
    return kOk;
  MAML_LOGI(TAG, "stream %d is DTS with an unknown profile; probing that track only (2 s window)", audio_index);
  int r = probe(audio_index, 2 * AV_TIME_BASE);
  if (r == kOk && !abort_.load())
    dts_profile_from_parser(audio_index);
  select(audio_sel_, sub_sel_);
  build_tracks();
  return r;
}

// The probe's decoder reports DTS-HD MA only once it has decoded the XLL
// lossless extension, and plain DTS when that fails; HRA likewise needs the
// XBR/X96 decode. libavcodec's dca parser reads the extension substream
// header instead (the asset's coding mode and extension mask), which is how
// Kodi's CAEStreamParser::SyncDTS tells DTS-HD MA from DTS-HD HRA without
// decoding. So after the probe the first packets of the track go through the
// parser, and an MA, HRA or Express result replaces a core profile. This
// reads packets: both callers seek afterwards (open: probed() is true; an
// audio switch re-seeks to the position).
void Demuxer::dts_profile_from_parser(int audio_index)
{
  AVStream *st = stream(audio_index);
  if (!st)
    return;
  int before = st->codecpar->profile;
  if (before == AV_PROFILE_DTS_HD_MA || before == AV_PROFILE_DTS_HD_MA_X || before == AV_PROFILE_DTS_HD_MA_X_IMAX ||
      before == AV_PROFILE_DTS_HD_HRA || before == AV_PROFILE_DTS_EXPRESS)
    return;
  AVCodecParserContext *pc = av_parser_init(AV_CODEC_ID_DTS);
  AVCodecContext *cc = avcodec_alloc_context3(nullptr);
  AVPacket *pkt = av_packet_alloc();
  if (!pc || !cc || !pkt) {
    MAML_LOGW(TAG, "no DTS parser in this libavcodec; keeping the probe's profile");
    if (pc)
      av_parser_close(pc);
    avcodec_free_context(&cc);
    av_packet_free(&pkt);
    return;
  }
  pc->flags |= PARSER_FLAG_COMPLETE_FRAMES;
  cc->codec_type = AVMEDIA_TYPE_AUDIO;
  cc->codec_id = AV_CODEC_ID_DTS;
  cc->profile = AV_PROFILE_UNKNOWN;
  for (unsigned i = 0; i < fmt_->nb_streams; i++)
    fmt_->streams[i]->discard = static_cast<int>(i) == audio_index ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  int64_t t0 = mono_us();
  deadline_mono_us_ = t0 + static_cast<int64_t>(timeout_ms_) * 1000;
  int found = 0, read = 0;
  while (found < 3 && read < 400 && !abort_.load()) {
    if (av_read_frame(fmt_, pkt) < 0)
      break;
    read++;
    if (pkt->stream_index == audio_index) {
      uint8_t *out = nullptr;
      int out_size = 0;
      av_parser_parse2(pc, cc, &out, &out_size, pkt->data, pkt->size, pkt->pts, pkt->dts, pkt->pos);
      found++;
      if (cc->profile != AV_PROFILE_UNKNOWN && cc->profile != AV_PROFILE_DTS)
        found = 3;
    }
    av_packet_unref(pkt);
  }
  deadline_mono_us_ = 0;
  int parsed = cc->profile;
  bool ext = parsed == AV_PROFILE_DTS_HD_MA || parsed == AV_PROFILE_DTS_HD_MA_X ||
             parsed == AV_PROFILE_DTS_HD_MA_X_IMAX || parsed == AV_PROFILE_DTS_HD_HRA || parsed == AV_PROFILE_DTS_EXPRESS;
  MAML_LOGI(TAG, "stream %d: probe profile %d, dca parser profile %d (%d packets read, %.0f ms)%s", audio_index, before,
            parsed, read, (mono_us() - t0) / 1000.0, ext ? "; using the parser's" : "");
  if (ext)
    st->codecpar->profile = parsed;
  av_parser_close(pc);
  avcodec_free_context(&cc);
  av_packet_free(&pkt);
}

void Demuxer::select(int audio_index, int subtitle_index)
{
  if (!fmt_)
    return;
  audio_sel_ = audio_index;
  sub_sel_ = subtitle_index;
  for (unsigned i = 0; i < fmt_->nb_streams; i++) {
    int idx = static_cast<int>(i);
    // A live source may come back to a stream it has left; read() sorts them out.
    AVMediaType t = fmt_->streams[i]->codecpar->codec_type;
    bool keep = idx == video_index_ || idx == audio_index || idx == subtitle_index ||
                (live_ && (t == AVMEDIA_TYPE_VIDEO || t == AVMEDIA_TYPE_AUDIO));
    fmt_->streams[i]->discard = keep ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
  }
}

int Demuxer::default_audio_index() const
{
  int first = -1;
  for (const TrackInfo &t : tracks_) {
    if (t.type != AVMEDIA_TYPE_AUDIO)
      continue;
    if (t.is_default)
      return t.index;
    if (first < 0)
      first = t.index;
  }
  return first;
}

const TrackInfo *Demuxer::track(int index) const
{
  for (const TrackInfo &t : tracks_)
    if (t.index == index)
      return &t;
  return nullptr;
}

AVStream *Demuxer::stream(int index) const
{
  if (!fmt_ || index < 0 || index >= static_cast<int>(fmt_->nb_streams))
    return nullptr;
  return fmt_->streams[index];
}

int64_t Demuxer::duration_ms() const
{
  if (!fmt_)
    return -1;
  if (fmt_->duration != AV_NOPTS_VALUE && fmt_->duration > 0)
    return fmt_->duration / 1000;
  // Without avformat_find_stream_info the format duration stays unset for
  // MP4 (the mov demuxer sets only the streams' durations); take the
  // longest stream.
  int64_t best = -1;
  for (unsigned i = 0; i < fmt_->nb_streams; i++) {
    const AVStream *st = fmt_->streams[i];
    if (st->duration == AV_NOPTS_VALUE || st->duration <= 0 || (st->disposition & AV_DISPOSITION_ATTACHED_PIC))
      continue;
    best = std::max(best, av_rescale_q(st->duration, st->time_base, AVRational{1, 1000}));
  }
  return best;
}

int64_t Demuxer::to_us(int stream_index, int64_t ts) const
{
  AVStream *st = stream(stream_index);
  if (!st || ts == AV_NOPTS_VALUE)
    return kNoPts;
  return av_rescale_q(ts, st->time_base, AVRational{1, 1000000});
}

static std::string meta(const AVStream *st, const char *key)
{
  const AVDictionaryEntry *e = av_dict_get(st->metadata, key, nullptr, 0);
  return e ? e->value : "";
}

void Demuxer::build_tracks()
{
  tracks_.clear();
  for (unsigned i = 0; i < fmt_->nb_streams; i++) {
    const AVStream *st = fmt_->streams[i];
    const AVCodecParameters *cp = st->codecpar;
    if (cp->codec_type != AVMEDIA_TYPE_VIDEO && cp->codec_type != AVMEDIA_TYPE_AUDIO &&
        cp->codec_type != AVMEDIA_TYPE_SUBTITLE)
      continue;
    if (cp->codec_type == AVMEDIA_TYPE_VIDEO && (st->disposition & AV_DISPOSITION_ATTACHED_PIC))
      continue;
    TrackInfo t;
    t.index = static_cast<int>(i);
    t.type = cp->codec_type;
    t.codec = avcodec_get_name(cp->codec_id);
    if (cp->codec_type == AVMEDIA_TYPE_VIDEO) {
      int depth = 0;
      video_profile_depth(cp, &t.profile, &depth);
    } else {
      const char *prof = avcodec_profile_name(cp->codec_id, cp->profile);
      t.profile = prof ? prof : "";
    }
    t.language = meta(st, "language");
    t.title = meta(st, "title");
    if (t.title.empty())
      t.title = meta(st, "handler_name");
    if (cp->codec_type == AVMEDIA_TYPE_AUDIO) {
      t.channels = cp->ch_layout.nb_channels;
      t.sample_rate = cp->sample_rate;
      char buf[128] = {0};
      if (cp->ch_layout.nb_channels > 0 && av_channel_layout_describe(&cp->ch_layout, buf, sizeof(buf)) > 0)
        t.channel_layout = buf;
    }
    if (cp->codec_type == AVMEDIA_TYPE_VIDEO || cp->codec_type == AVMEDIA_TYPE_SUBTITLE) {
      t.width = cp->width;
      t.height = cp->height;
    }
    if (cp->codec_type == AVMEDIA_TYPE_SUBTITLE) {
      const AVCodecDescriptor *d = avcodec_descriptor_get(cp->codec_id);
      t.bitmap = d && (d->props & AV_CODEC_PROP_BITMAP_SUB);
    }
    t.is_default = st->disposition & AV_DISPOSITION_DEFAULT;
    t.forced = st->disposition & AV_DISPOSITION_FORCED;
    t.hearing_impaired = st->disposition & AV_DISPOSITION_HEARING_IMPAIRED;
    t.visual_impaired = st->disposition & AV_DISPOSITION_VISUAL_IMPAIRED;
    t.commentary = st->disposition & AV_DISPOSITION_COMMENT;
    t.original = st->disposition & AV_DISPOSITION_ORIGINAL;
    t.dub = st->disposition & AV_DISPOSITION_DUB;
    tracks_.push_back(std::move(t));
  }
}

// Profile name and luma bit depth of a video stream. Without a probe the
// Matroska header leaves profile and pixel format unset; the hvcC record has
// both (ISO/IEC 14496-15 8.3.3.1: byte 1 low 5 bits general_profile_idc,
// byte 17 low 3 bits bitDepthLumaMinus8), avcC byte 1 is profile_idc.
static void video_profile_depth(const AVCodecParameters *cp, std::string *name, int *depth_out)
{
  int profile = cp->profile;
  int depth = 0;
  if (cp->format != AV_PIX_FMT_NONE) {
    const AVPixFmtDescriptor *pd = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(cp->format));
    if (pd)
      depth = pd->comp[0].depth;
  }
  if (cp->codec_id == AV_CODEC_ID_HEVC && cp->extradata_size >= 23 && cp->extradata[0] == 1) {
    if (profile == AV_PROFILE_UNKNOWN)
      profile = cp->extradata[1] & 0x1f;
    if (!depth)
      depth = (cp->extradata[17] & 7) + 8;
  }
  if (cp->codec_id == AV_CODEC_ID_H264 && cp->extradata_size >= 4 && cp->extradata[0] == 1 &&
      profile == AV_PROFILE_UNKNOWN)
    profile = cp->extradata[1];
  if (!depth)
    depth = cp->bits_per_raw_sample > 0 ? cp->bits_per_raw_sample : 8;
  const char *pn = avcodec_profile_name(cp->codec_id, profile);
  *name = pn ? pn : "";
  *depth_out = depth;
}

VideoInfo Demuxer::video_info() const
{
  const AVStream *st = stream(video_index_);
  if (!st)
    return VideoInfo();
  VideoInfo v = describe_video(video_index_, st->codecpar, st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate);
  // The finest step between two frames is a whole number of times smaller
  // than the average one, or the frames do not come evenly.
  if (st->avg_frame_rate.num > 0 && st->r_frame_rate.num > 0) {
    double n = av_q2d(st->r_frame_rate) / av_q2d(st->avg_frame_rate);
    v.uneven_rate = std::fabs(n - std::round(n)) > 0.02 * n;
  }
  return v;
}

VideoInfo Demuxer::describe_video(int index, const AVCodecParameters *cp, AVRational rate) const
{
  VideoInfo v;
  v.stream_index = index;
  v.codec = avcodec_get_name(cp->codec_id);
  v.width = cp->width;
  v.height = cp->height;
  v.frame_rate = snap_frame_rate(rate);

  video_profile_depth(cp, &v.profile, &v.bit_depth);

  v.dv = dv_config_from(cp);
  // Provisional FEL decision from the container record: Profile 4 or 7 with
  // an EL is taken as FEL until the video module reads el_type from the RPU
  // (MEL titles exist). The DV policy option overrides it.
  v.fel = v.dv.present && (v.dv.profile == 4 || v.dv.profile == 7) && v.dv.el_present;
  v.fel_source = "config";
  v.hdr = hdr_type_from(cp, v.dv);
  const char *trc = av_color_transfer_name(cp->color_trc);
  const char *prim = av_color_primaries_name(cp->color_primaries);
  v.color_trc = trc ? trc : "";
  v.color_primaries = prim ? prim : "";
  return v;
}

int Demuxer::seek_ms(int64_t position_ms)
{
  if (!fmt_)
    return MAML_ERR_STATE;
  if (position_ms < 0)
    position_ms = 0;
  int64_t ts_us = position_ms * 1000 + start_us_ - offset_us_;
  // The next packets are elsewhere on purpose: that is no jump.
  for (LiveStream &s : live_streams_)
    s.last_us = kNoPts;
  newest_us_ = kNoPts;
  int r;
  deadline_mono_us_ = mono_us() + patience_us();
  if (video_index_ >= 0) {
    AVStream *st = fmt_->streams[video_index_];
    int64_t ts = av_rescale_q(ts_us, AV_TIME_BASE_Q, st->time_base);
    r = avformat_seek_file(fmt_, video_index_, INT64_MIN, ts, ts, AVSEEK_FLAG_BACKWARD);
    if (r < 0)
      r = av_seek_frame(fmt_, video_index_, ts, AVSEEK_FLAG_BACKWARD);
  } else {
    r = avformat_seek_file(fmt_, -1, INT64_MIN, ts_us, ts_us, 0);
  }
  deadline_mono_us_ = 0;
  MAML_LOGI(TAG, "seek to %lld ms on stream %d: %s", static_cast<long long>(position_ms), video_index_,
            r < 0 ? averr(r).c_str() : "ok");
  return r < 0 ? MAML_ERR_IO : kOk;
}

// ---------------------------------------------------------------- live sources

Demuxer::LiveStream &Demuxer::live(int index)
{
  while (live_streams_.size() <= static_cast<size_t>(index)) {
    LiveStream s;
    s.codec = fmt_->streams[live_streams_.size()]->codecpar->codec_id;
    live_streams_.push_back(std::move(s));
  }
  return live_streams_[static_cast<size_t>(index)];
}

// A packet of a stream that is not selected: whether that stream takes the
// place of the selected one of its kind. It does when the program no longer
// has the selected one, or when there was none and this one is new.
bool Demuxer::take_live(int index, const AVPacket *pkt)
{
  AVMediaType type = fmt_->streams[index]->codecpar->codec_type;
  if (type != AVMEDIA_TYPE_VIDEO && type != AVMEDIA_TYPE_AUDIO)
    return false;
  int &selected = type == AVMEDIA_TYPE_VIDEO ? video_index_ : audio_sel_;
  if (selected < 0) {
    if (type == AVMEDIA_TYPE_VIDEO || static_cast<unsigned>(index) < known_streams_)
      return false;
  } else if (av_find_program_from_stream(fmt_, nullptr, selected) ||
             !av_find_program_from_stream(fmt_, nullptr, index)) {
    return false;
  }
  // A decoder can only begin at a key frame.
  if (type == AVMEDIA_TYPE_VIDEO && !(pkt->flags & AV_PKT_FLAG_KEY))
    return false;
  MAML_LOGI(TAG, "live: %s stream %d takes the place of %d", av_get_media_type_string(type), index, selected);
  selected = index;
  LiveStream &s = live(index);
  s.codec = AV_CODEC_ID_NONE;
  s.tries = 0;
  s.last_us = kNoPts;
  s.joined = false;
  return true;
}

// What the header of a file would have told, from the stream itself: decodes
// one packet. False when that packet does not decode.
static bool learn_format(const AVStream *st, const AVPacket *pkt, AVCodecParameters *out, AVRational *rate)
{
  const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext *c = codec ? avcodec_alloc_context3(codec) : nullptr;
  AVPacket *in = av_packet_clone(pkt);
  AVFrame *frame = av_frame_alloc();
  bool ok = false;
  if (c && in && frame) {
    c->pkt_timebase = st->time_base;
    c->thread_count = 1;
    if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
      // The parameter sets: the video module reads the colours from them.
      const AVBitStreamFilter *f = av_bsf_get_by_name("extract_extradata");
      AVBSFContext *b = nullptr;
      if (f && av_bsf_alloc(f, &b) == 0) {
        b->par_in->codec_type = AVMEDIA_TYPE_VIDEO;
        b->par_in->codec_id = st->codecpar->codec_id;
        AVPacket *q = av_packet_clone(pkt);
        if (q && av_bsf_init(b) == 0 && av_bsf_send_packet(b, q) == 0 && av_bsf_receive_packet(b, q) == 0) {
          size_t size = 0;
          const uint8_t *data = av_packet_get_side_data(q, AV_PKT_DATA_NEW_EXTRADATA, &size);
          if (data && size) {
            c->extradata = static_cast<uint8_t *>(av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE));
            if (c->extradata) {
              memcpy(c->extradata, data, size);
              c->extradata_size = static_cast<int>(size);
            }
          }
        }
        av_packet_free(&q);
      }
      av_bsf_free(&b);
    }
    if (avcodec_open2(c, codec, nullptr) == 0 && avcodec_send_packet(c, in) == 0) {
      avcodec_send_packet(c, nullptr);
      ok = avcodec_receive_frame(c, frame) == 0 && avcodec_parameters_from_context(out, c) == 0;
      *rate = c->framerate;
    }
  }
  av_frame_free(&frame);
  av_packet_free(&in);
  avcodec_free_context(&c);
  return ok;
}

static bool same_picture(const VideoInfo &a, const VideoInfo &b)
{
  double ra = a.frame_rate.den ? av_q2d(a.frame_rate) : 0, rb = b.frame_rate.den ? av_q2d(b.frame_rate) : 0;
  bool rate = ra <= 0 || rb <= 0 || std::fabs(ra / rb - 1.0) < 0.0005;
  return rate && a.codec == b.codec && a.width == b.width && a.height == b.height && a.bit_depth == b.bit_depth &&
         a.hdr == b.hdr;
}

// Gives the stream a new format when it needs one: it has just been taken, or
// the source it now comes from uses another codec, or another picture size or
// rate. False when the packet cannot be used, because the format is not known
// yet.
bool Demuxer::refresh_format(int index, const AVPacket *pkt)
{
  AVStream *st = fmt_->streams[index];
  LiveStream &s = live(index);
  bool video = index == video_index_;
  bool key = pkt->flags & AV_PKT_FLAG_KEY;
  bool must = s.codec != st->codecpar->codec_id;
  if (!must && !(video && s.check && key))
    return true;
  if (video && !key)
    return false;
  auto f = std::make_shared<StreamFormat>();
  if (!f->codecpar)
    return false;
  AVRational rate{0, 1};
  if (!learn_format(st, pkt, f->codecpar, &rate)) {
    if (!must)
      return true;  // the next key frame tells
    if (++s.tries < kFormatTries)
      return false;
    MAML_LOGW(TAG, "live: the format of stream %d cannot be read; going by its codec", index);
    f->codecpar->codec_type = st->codecpar->codec_type;
    f->codecpar->codec_id = st->codecpar->codec_id;
  }
  s.check = false;
  s.tries = 0;
  if (video) {
    f->video = describe_video(index, f->codecpar, rate.num > 0 ? rate : live_video_.frame_rate);
    if (!must && same_picture(f->video, live_video_))
      return true;
    live_video_ = f->video;
  }
  s.codec = st->codecpar->codec_id;
  f->index = index;
  f->time_base = st->time_base;
  avcodec_parameters_copy(st->codecpar, f->codecpar);
  build_tracks();
  f->tracks = tracks_;
  if (video)
    MAML_LOGI(TAG, "live: stream %d is now %s %dx%d, %.3f fps", index, f->video.codec.c_str(), f->video.width,
              f->video.height, f->video.frame_rate.den ? av_q2d(f->video.frame_rate) : 0.0);
  else
    MAML_LOGI(TAG, "live: stream %d is now %s, %d Hz, %d ch", index, avcodec_get_name(f->codecpar->codec_id),
              f->codecpar->sample_rate, f->codecpar->ch_layout.nb_channels);
  s.format = std::move(f);
  return true;
}

// Moves the packet's timestamps from the container's time to the joined one.
// The first stream whose time jumps, away from its own last packet and from
// the other streams too, brings the new source: its time is laid onto the end
// of what was handed on before. The other streams follow with the same offset,
// each at its own jump, because packets of the old source may still come.
void Demuxer::join_time(int index, AVPacket *pkt)
{
  LiveStream &s = live(index);
  int64_t t = to_us(index, pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pkt->pts);
  if (t != kNoPts) {
    bool goes_on = s.last_us != kNoPts && t >= s.last_us - kGapUs / 2 && t <= s.last_us + kGapUs;
    if (!goes_on) {
      bool subtitle = index != video_index_ && index != audio_sel_;
      int64_t limit = s.joined && s.last_us != kNoPts ? kNearUs : kNearNewUs;
      if (!subtitle && newest_us_ != kNoPts && std::llabs(t - newest_us_) > limit) {
        offset_us_ = end_us_ - t;
        for (LiveStream &o : live_streams_)
          o.joined = false;
        if (video_index_ >= 0)
          live(video_index_).check = true;
        MAML_LOGI(TAG, "live: the time jumps from %.3f s to %.3f s on stream %d; it goes on from %.3f s",
                  newest_us_ / 1e6, t / 1e6, index, end_us_ / 1e6);
      }
      s.offset_us = offset_us_;
      s.joined = true;
    }
    s.last_us = t;
    if (s.joined)
      newest_us_ = t;
    int64_t end = t + s.offset_us + (pkt->duration > 0 ? to_us(index, pkt->duration) : 0);
    if (end_us_ == kNoPts || end > end_us_)
      end_us_ = end;
  }
  if (!s.offset_us)
    return;
  int64_t shift = av_rescale_q(s.offset_us, AVRational{1, 1000000}, fmt_->streams[index]->time_base);
  if (pkt->pts != AV_NOPTS_VALUE)
    pkt->pts += shift;
  if (pkt->dts != AV_NOPTS_VALUE)
    pkt->dts += shift;
}

int Demuxer::read(Packet &out)
{
  if (!fmt_)
    return AVERROR(EINVAL);
  AVPacket *pkt = av_packet_alloc();
  if (!pkt)
    return AVERROR(ENOMEM);
  for (;;) {
    deadline_mono_us_ = network_ ? mono_us() + patience_us() : 0;
    int r = av_read_frame(fmt_, pkt);
    deadline_mono_us_ = 0;
    if (r < 0) {
      av_packet_free(&pkt);
      if (abort_.load())
        return AVERROR_EXIT;
      return r;
    }
    int idx = pkt->stream_index;
    if (idx != video_index_ && idx != audio_sel_ && idx != sub_sel_ && !(live_ && take_live(idx, pkt))) {
      av_packet_unref(pkt);
      continue;
    }
    if (live_) {
      join_time(idx, pkt);
      if (idx != sub_sel_ && !refresh_format(idx, pkt)) {
        av_packet_unref(pkt);
        continue;
      }
      out.format = live(idx).format;
    }
    out.pkt = pkt;
    out.stream_index = idx;
    out.pts_us = to_us(idx, pkt->pts);
    out.dts_us = to_us(idx, pkt->dts);
    out.duration_us = pkt->duration > 0 ? to_us(idx, pkt->duration) : 0;
    out.keyframe = pkt->flags & AV_PKT_FLAG_KEY;
    return 0;
  }
}

}  // namespace maml
