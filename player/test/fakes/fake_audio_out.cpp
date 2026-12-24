// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test fake: a stand-in for this module, kept in test/ so the
// core tests do not depend on the real module (which needs the box).
// The library itself builds the module from src/; this file is linked only
// into the tests.
#include <algorithm>
#include <condition_variable>
#include <mutex>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include "audio_out.h"
#include "json.h"
#include "log.h"

namespace maml {
namespace {

constexpr int64_t kAheadUs = 500000;

static const char *route_for(const AVCodecParameters *cp, const PassthroughCaps &caps, bool &passthrough)
{
  passthrough = true;
  switch (cp->codec_id) {
  case AV_CODEC_ID_TRUEHD:
    if (caps.truehd)
      return "truehd -> surround71:CARD=AMLAUGESOUND,DEV=0 (8 ch 192 kHz, Tdm_B)";
    break;
  case AV_CODEC_ID_DTS:
    if ((cp->profile == AV_PROFILE_DTS_HD_MA || cp->profile == AV_PROFILE_DTS_HD_MA_X ||
         cp->profile == AV_PROFILE_DTS_HD_MA_X_IMAX) && caps.dtshd)
      return "dts-hd ma -> surround71:CARD=AMLAUGESOUND,DEV=0 (8 ch 192 kHz, Tdm_B)";
    if (cp->profile == AV_PROFILE_DTS_HD_HRA && caps.dtshd)
      return "dts-hd hra -> hdmi:CARD=AMLAUGESOUND,DEV=0 (2 ch 192 kHz, Spdif_b)";
    if (caps.dts)
      return "dts -> hdmi:CARD=AMLAUGESOUND,DEV=0 (2 ch, Spdif_b)";
    break;
  case AV_CODEC_ID_EAC3:
    if (caps.eac3)
      return "eac3 -> hdmi:CARD=AMLAUGESOUND,DEV=0 (2 ch 4x rate, Spdif_b)";
    break;
  case AV_CODEC_ID_AC3:
    if (caps.ac3)
      return "ac3 -> hdmi:CARD=AMLAUGESOUND,DEV=0 (2 ch, Spdif_b)";
    break;
  default:
    break;
  }
  passthrough = false;
  return "pcm decode -> surround71:CARD=AMLAUGESOUND,DEV=0";
}

class StubAudioOut final : public AudioOut {
 public:
  int open(const AudioParams &p, const ModuleContext &ctx) override
  {
    bool pt;
    const char *route = route_for(p.codecpar, p.passthrough, pt);
    info_.format = avcodec_get_name(p.codecpar->codec_id);
    info_.passthrough = pt;
    info_.device = "stub";
    MAML_LOGW("audio", "FAKE audio output for stream %d (%s): the real module would route %s; nothing is played",
              p.stream_index, info_.format.c_str(), route);
    if (ctx.hooks) {
      ctx.hooks->update_output("audio_format", json_quote(info_.format + (pt ? "-passthrough" : "-pcm")));
      ctx.hooks->update_output("audio_device", json_quote("stub"));
      ctx.hooks->update_output("passthrough", pt ? "true" : "false");
    }
    return kOk;
  }

  int write(const Packet &pkt, int timeout_ms) override
  {
    std::unique_lock<std::mutex> l(m_);
    if (!cv_.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] {
          return end_ == kNoPts || end_ - clock_locked(mono_us()) < kAheadUs;
        }))
      return kErrAgain;
    int64_t pts = pkt.pts_us != kNoPts ? pkt.pts_us : pkt.dts_us;
    int64_t dur = pkt.duration_us > 0 ? pkt.duration_us : 32000;
    if (pts == kNoPts)
      pts = end_ != kNoPts ? end_ : 0;
    if (first_ == kNoPts) {
      first_ = pts;
      pos_ = pts;
    }
    end_ = std::max(end_ == kNoPts ? pts : end_, pts + dur);
    return kOk;
  }

  void write_eos() override
  {
    std::lock_guard<std::mutex> l(m_);
    eos_ = true;
  }

  bool drained() override
  {
    std::lock_guard<std::mutex> l(m_);
    return eos_ && (end_ == kNoPts || clock_locked(mono_us()) >= end_);
  }

  void pause(bool paused) override
  {
    std::lock_guard<std::mutex> l(m_);
    int64_t now = mono_us();
    if (paused && !paused_)
      pos_ = clock_locked(now);
    if (!paused && paused_) {
      anchor_mono_ = now;
      if (first_ != kNoPts)
        played_ = true;
    }
    paused_ = paused;
    cv_.notify_all();
  }

  void flush() override
  {
    std::lock_guard<std::mutex> l(m_);
    first_ = end_ = pos_ = kNoPts;
    played_ = false;
    eos_ = false;
    anchor_mono_ = mono_us();
    cv_.notify_all();
  }

  bool clock(int64_t *pts_us, int64_t *mono) override
  {
    std::lock_guard<std::mutex> l(m_);
    int64_t now = mono_us();
    if (!played_ && !paused_ && first_ != kNoPts) {
      // First data after a flush while running.
      played_ = true;
      anchor_mono_ = now;
    }
    if (!played_)
      return false;
    *pts_us = clock_locked(now);
    *mono = now;
    return true;
  }

  int64_t delay_us() override
  {
    std::lock_guard<std::mutex> l(m_);
    if (end_ == kNoPts)
      return 0;
    return std::max<int64_t>(0, end_ - clock_locked(mono_us()));
  }

  void close() override {}

  AudioOutInfo info() override
  {
    std::lock_guard<std::mutex> l(m_);
    return info_;
  }

 private:
  // pos_ is the clock at anchor_mono_; it runs while not paused and stops
  // at end_ (nothing more was written).
  int64_t clock_locked(int64_t now) const
  {
    if (pos_ == kNoPts)
      return kNoPts;
    if (paused_ || !played_)
      return pos_;
    int64_t c = pos_ + (now - anchor_mono_);
    return end_ != kNoPts ? std::min(c, end_) : c;
  }

  std::mutex m_;
  std::condition_variable cv_;
  AudioOutInfo info_;
  int64_t first_ = kNoPts, end_ = kNoPts, pos_ = kNoPts;
  int64_t anchor_mono_ = 0;
  bool paused_ = true;
  bool played_ = false;
  bool eos_ = false;
};

}  // namespace

std::unique_ptr<AudioOut> create_audio_out()
{
  return std::make_unique<StubAudioOut>();
}

}  // namespace maml
