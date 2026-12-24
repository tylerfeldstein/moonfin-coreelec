// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test fake: a stand-in for this module, kept in test/ so the
// core tests do not depend on the real module (which needs the box).
// The library itself builds the module from src/; this file is linked only
// into the tests.
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include "log.h"
#include "subtitle_dec.h"

namespace maml {
namespace {

class StubSubtitleDec final : public SubtitleDec {
 public:
  int open(const SubtitleParams &p, const ModuleContext &) override
  {
    id_ = p.codecpar->codec_id;
    const AVCodecDescriptor *d = avcodec_descriptor_get(id_);
    bitmap_ = d && (d->props & AV_CODEC_PROP_BITMAP_SUB);
    MAML_LOGW("subs", "FAKE subtitle decoder for stream %d (%s)%s", p.stream_index, avcodec_get_name(id_),
              bitmap_ ? ": bitmap subtitles are not decoded by the stub" : "");
    return kOk;
  }

  int decode(const Packet &pkt, std::vector<SubtitleCue> &out) override
  {
    if (bitmap_ || !pkt.pkt || pkt.pkt->size <= 0)
      return kOk;
    const char *data = reinterpret_cast<const char *>(pkt.pkt->data);
    size_t size = static_cast<size_t>(pkt.pkt->size);
    if (id_ == AV_CODEC_ID_MOV_TEXT) {
      if (size < 2)
        return kOk;
      size_t n = (static_cast<uint8_t>(data[0]) << 8) | static_cast<uint8_t>(data[1]);
      data += 2;
      size = std::min(size - 2, n);
    }
    SubtitleCue c;
    c.kind = (id_ == AV_CODEC_ID_ASS || id_ == AV_CODEC_ID_SSA) ? SubtitleCue::Kind::Ass : SubtitleCue::Kind::Text;
    c.start_us = pkt.pts_us;
    c.end_us = pkt.pts_us != kNoPts && pkt.duration_us > 0 ? pkt.pts_us + pkt.duration_us : kNoPts;
    c.text.assign(data, size);
    while (!c.text.empty() && (c.text.back() == '\0' || c.text.back() == '\n' || c.text.back() == '\r'))
      c.text.pop_back();
    out.push_back(std::move(c));
    return kOk;
  }

  void flush() override {}
  void close() override {}

 private:
  AVCodecID id_ = AV_CODEC_ID_NONE;
  bool bitmap_ = false;
};

}  // namespace

std::unique_ptr<SubtitleDec> create_subtitle_dec()
{
  return std::make_unique<StubSubtitleDec>();
}

}  // namespace maml
