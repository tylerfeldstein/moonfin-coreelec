// SPDX-License-Identifier: GPL-2.0-or-later
//
// SubtitleDec (src/internal/subtitle_dec.h).
//
// Text tracks are turned into cues without libavcodec where the payload is
// already the cue text, so the markup Moonfin draws is kept and nothing is
// lost in a round trip through ASS:
//   - SubRip and plain text (S_TEXT/UTF8, S_TEXT/ASCII): the payload;
//   - ASS/SSA: the payload is the dialogue line libavcodec and Matroska use
//     ("ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text"),
//     passed on unchanged as Kind::Ass for Moonfin's ASS renderer (the core
//     sends the script header once per selected track);
//   - WebVTT: the payload with voice and class spans removed, plus the cue
//     settings side data for the line position;
//   - mov_text (3GPP timed text in MP4): parsed here, style box to tags.
// Every other text codec libavcodec knows (MicroDVD, SubViewer, SAMI,
// JACOsub, ...) is decoded with libavcodec to ASS and reduced to cue text.
//
// Bitmap tracks (PGS, DVB, DVD, XSUB) are decoded with libavcodec. Each
// AVSubtitle becomes one cue: its rects converted from palette indexes to
// straight-alpha RGBA, on the canvas the stream itself declares (the PGS
// presentation composition segment's video size, the DVB display
// definition segment, the VobSub "size:" line), and an AVSubtitle without
// rects becomes Kind::Clear. PGS has no end time (FFmpeg reports
// UINT32_MAX): the cue lasts until the next one of the stream, which is
// what end_us = kNoPts means. DVB pages carry their time-out as the end.
#include <algorithm>
#include <climits>
#include <cstring>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

#include "log.h"
#include "subtitle_dec.h"
#include "text_cues.h"

namespace maml {
namespace {

constexpr const char *TAG = "subs";

enum class Mode { Srt, Ass, WebVtt, MovText, LavcText, LavcBitmap };

class AvSubtitleDec final : public SubtitleDec {
 public:
  ~AvSubtitleDec() override { close(); }

  int open(const SubtitleParams &p, const ModuleContext &) override
  {
    close();
    params_ = p;
    if (!p.codecpar)
      return MAML_ERR_INVALID;
    id_ = p.codecpar->codec_id;
    const AVCodecDescriptor *d = avcodec_descriptor_get(id_);
    bool bitmap = d && (d->props & AV_CODEC_PROP_BITMAP_SUB);
    switch (id_) {
    case AV_CODEC_ID_SUBRIP:
    case AV_CODEC_ID_TEXT: mode_ = Mode::Srt; break;
    case AV_CODEC_ID_ASS:
    case AV_CODEC_ID_SSA: mode_ = Mode::Ass; break;
    case AV_CODEC_ID_WEBVTT: mode_ = Mode::WebVtt; break;
    case AV_CODEC_ID_MOV_TEXT: mode_ = Mode::MovText; break;
    default: mode_ = bitmap ? Mode::LavcBitmap : Mode::LavcText; break;
    }
    if (mode_ == Mode::LavcBitmap || mode_ == Mode::LavcText) {
      int r = open_codec();
      if (r != kOk)
        return r;
    }
    MAML_LOGI(TAG, "stream %d: %s (%s)", p.stream_index, avcodec_get_name(id_), mode_name());
    return kOk;
  }

  int decode(const Packet &pkt, std::vector<SubtitleCue> &out) override
  {
    if (!pkt.pkt)
      return kOk;
    const uint8_t *data = pkt.pkt->data;
    size_t size = pkt.pkt->size > 0 ? static_cast<size_t>(pkt.pkt->size) : 0;
    switch (mode_) {
    case Mode::Srt: return text_cue(pkt, subs::srt_payload_to_text(data, size), SubtitleCue::Kind::Text, out);
    case Mode::Ass: {
      // The dialogue line as it is; only line ends and NULs are trimmed.
      std::string line = data && size ? std::string(reinterpret_cast<const char *>(data), size) : std::string();
      while (!line.empty() && (line.back() == '\0' || line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
      return text_cue(pkt, line, SubtitleCue::Kind::Ass, out);
    }
    case Mode::WebVtt: {
      size_t ssize = 0;
      const uint8_t *s = av_packet_get_side_data(pkt.pkt, AV_PKT_DATA_WEBVTT_SETTINGS, &ssize);
      std::string settings = s && ssize ? std::string(reinterpret_cast<const char *>(s), ssize) : std::string();
      return text_cue(pkt, subs::webvtt_payload_to_text(data, size, settings), SubtitleCue::Kind::Text, out);
    }
    case Mode::MovText: return text_cue(pkt, subs::movtext_payload_to_text(data, size), SubtitleCue::Kind::Text, out);
    case Mode::LavcText:
    case Mode::LavcBitmap: return decode_lavc(pkt, out);
    }
    return kOk;
  }

  void flush() override
  {
    // PGS keeps composition, palette and object state between packets, and
    // a .sup file delivers one segment per packet. Reopening the decoder
    // forgets a half-read display set from before the seek; it is cheap
    // (no allocation beyond the context).
    if (ctx_)
      open_codec();
  }

  void close() override { avcodec_free_context(&ctx_); }

 private:
  const char *mode_name() const
  {
    switch (mode_) {
    case Mode::Srt: return "text";
    case Mode::Ass: return "ass line";
    case Mode::WebVtt: return "webvtt";
    case Mode::MovText: return "mov_text";
    case Mode::LavcText: return "libavcodec text";
    case Mode::LavcBitmap: return "libavcodec bitmap";
    }
    return "?";
  }

  int open_codec()
  {
    avcodec_free_context(&ctx_);
    const AVCodec *codec = avcodec_find_decoder(id_);
    if (!codec) {
      MAML_LOGW(TAG, "no decoder for %s in this libavcodec", avcodec_get_name(id_));
      return MAML_ERR_UNSUPPORTED;
    }
    ctx_ = avcodec_alloc_context3(codec);
    if (!ctx_)
      return MAML_ERR_NOMEM;
    if (avcodec_parameters_to_context(ctx_, params_.codecpar) < 0) {
      avcodec_free_context(&ctx_);
      return MAML_ERR_INVALID;
    }
    ctx_->pkt_timebase = params_.time_base;
    int r = avcodec_open2(ctx_, codec, nullptr);
    if (r < 0) {
      char e[AV_ERROR_MAX_STRING_SIZE];
      av_strerror(r, e, sizeof(e));
      MAML_LOGW(TAG, "cannot open the %s decoder: %s", avcodec_get_name(id_), e);
      avcodec_free_context(&ctx_);
      return MAML_ERR_UNSUPPORTED;
    }
    return kOk;
  }

  static int text_cue(const Packet &pkt, std::string text, SubtitleCue::Kind kind, std::vector<SubtitleCue> &out)
  {
    // An empty sample is a gap (MP4 fills the time between cues with them);
    // the previous cue carries its own end, so nothing is sent.
    if (text.empty() || pkt.pts_us == kNoPts)
      return kOk;
    SubtitleCue c;
    c.kind = kind;
    c.start_us = pkt.pts_us;
    c.end_us = pkt.duration_us > 0 ? pkt.pts_us + pkt.duration_us : kNoPts;
    c.text = std::move(text);
    out.push_back(std::move(c));
    return kOk;
  }

  int decode_lavc(const Packet &pkt, std::vector<SubtitleCue> &out)
  {
    if (!ctx_)
      return MAML_ERR_STATE;
    AVSubtitle sub;
    memset(&sub, 0, sizeof(sub));
    int got = 0;
    int r = avcodec_decode_subtitle2(ctx_, &sub, &got, pkt.pkt);
    if (r < 0)
      return MAML_ERR_INVALID;
    if (!got)
      return kOk;

    // sub.pts is the packet's pts in microseconds of media time (FFmpeg
    // rescales it with pkt_timebase), or the presentation segment's pts for
    // PGS; display times are milliseconds relative to it.
    int64_t base = sub.pts != AV_NOPTS_VALUE ? static_cast<int64_t>(sub.pts) : pkt.pts_us;
    if (base == kNoPts) {
      avsubtitle_free(&sub);
      return kOk;
    }
    SubtitleCue c;
    c.start_us = base + static_cast<int64_t>(sub.start_display_time) * 1000;
    c.end_us = kNoPts;
    if (sub.end_display_time != 0 && sub.end_display_time != UINT32_MAX && sub.end_display_time > sub.start_display_time)
      c.end_us = base + static_cast<int64_t>(sub.end_display_time) * 1000;

    if (mode_ == Mode::LavcText) {
      std::string text;
      for (unsigned i = 0; i < sub.num_rects; i++) {
        const AVSubtitleRect *rect = sub.rects[i];
        std::string t;
        if (rect->type == SUBTITLE_ASS && rect->ass)
          t = subs::ass_text_to_cue_text(subs::ass_dialogue_text_field(rect->ass));
        else if (rect->type == SUBTITLE_TEXT && rect->text)
          t = subs::normalize_lines(rect->text);
        if (!t.empty())
          text += (text.empty() ? "" : "\n") + t;
      }
      avsubtitle_free(&sub);
      if (pkt.duration_us > 0)
        c.end_us = c.start_us + pkt.duration_us;
      if (text.empty())
        return kOk;
      c.kind = SubtitleCue::Kind::Text;
      c.text = std::move(text);
      out.push_back(std::move(c));
      return kOk;
    }

    canvas(c.canvas_width, c.canvas_height);
    for (unsigned i = 0; i < sub.num_rects; i++) {
      const AVSubtitleRect *rect = sub.rects[i];
      if (rect->type != SUBTITLE_BITMAP || rect->w <= 0 || rect->h <= 0 || !rect->data[0] || !rect->data[1])
        continue;
      SubtitleCue::Rect o;
      o.x = rect->x;
      o.y = rect->y;
      o.width = rect->w;
      o.height = rect->h;
      o.stride = rect->w * 4;
      o.forced = rect->flags & AV_SUBTITLE_FLAG_FORCED;
      o.rgba.resize(static_cast<size_t>(o.stride) * static_cast<size_t>(o.height));
      // The palette is nb_colors 32-bit words, 0xAARRGGBB in native byte
      // order, alpha not premultiplied (FFmpeg's PAL8 convention).
      uint32_t pal[256] = {0};
      memcpy(pal, rect->data[1], static_cast<size_t>(std::min(rect->nb_colors, 256)) * 4);
      for (int y = 0; y < rect->h; y++) {
        const uint8_t *src = rect->data[0] + static_cast<ptrdiff_t>(y) * rect->linesize[0];
        uint8_t *dst = o.rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(o.stride);
        for (int x = 0; x < rect->w; x++) {
          uint32_t v = pal[src[x]];
          dst[4 * x + 0] = static_cast<uint8_t>(v >> 16);
          dst[4 * x + 1] = static_cast<uint8_t>(v >> 8);
          dst[4 * x + 2] = static_cast<uint8_t>(v);
          dst[4 * x + 3] = static_cast<uint8_t>(v >> 24);
        }
      }
      c.rects.push_back(std::move(o));
    }
    avsubtitle_free(&sub);
    c.kind = c.rects.empty() ? SubtitleCue::Kind::Clear : SubtitleCue::Kind::Bitmap;
    out.push_back(std::move(c));
    return kOk;
  }

  // The canvas the rects are placed on: what the stream declared (the
  // decoder sets the context size from the PGS PCS, the DVB DDS, the VobSub
  // "size:" line), else the container's size for the track, else DVB's
  // default 720x576 (EN 300 743: no DDS means a 720x576 display), else the
  // video size.
  void canvas(int &w, int &h) const
  {
    w = ctx_ ? ctx_->width : 0;
    h = ctx_ ? ctx_->height : 0;
    if (w <= 0 || h <= 0) {
      w = params_.codecpar->width;
      h = params_.codecpar->height;
    }
    if ((w <= 0 || h <= 0) && id_ == AV_CODEC_ID_DVB_SUBTITLE) {
      w = 720;
      h = 576;
    }
    if (w <= 0 || h <= 0) {
      w = params_.video_width;
      h = params_.video_height;
    }
    if (w <= 0 || h <= 0) {
      w = 1920;
      h = 1080;
    }
  }

  SubtitleParams params_;
  AVCodecID id_ = AV_CODEC_ID_NONE;
  Mode mode_ = Mode::Srt;
  AVCodecContext *ctx_ = nullptr;
};

}  // namespace

std::unique_ptr<SubtitleDec> create_subtitle_dec()
{
  return std::make_unique<AvSubtitleDec>();
}

}  // namespace maml
