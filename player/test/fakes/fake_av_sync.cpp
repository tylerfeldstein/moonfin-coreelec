// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test fake: a stand-in for this module, kept in test/ so the
// core tests do not depend on the real module (which needs the box).
// The library itself builds the module from src/; this file is linked only
// into the tests.
#include <algorithm>
#include <mutex>

#include "audio_out.h"
#include "av_sync.h"
#include "common.h"
#include "log.h"

namespace maml {
namespace {

class StubAvSync final : public AvSync {
 public:
  void set_audio(AudioOut *audio) override
  {
    std::lock_guard<std::mutex> l(m_);
    audio_ = audio;
  }

  void reset(int64_t start_pts_us) override
  {
    std::lock_guard<std::mutex> l(m_);
    anchored_ = false;
    frozen_ = kNoPts;
    start_ = start_pts_us;
    stats_.reanchors++;
  }

  void set_paused(bool paused) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (paused == paused_)
      return;
    int64_t now = mono_us();
    if (paused) {
      frozen_ = wall_clock_locked(now);
    } else if (anchored_ && frozen_ != kNoPts) {
      anchor_pts_ = frozen_;
      anchor_mono_ = now;
    }
    paused_ = paused;
  }

  void set_speed(double speed) override
  {
    std::lock_guard<std::mutex> l(m_);
    int64_t now = mono_us();
    if (anchored_ && !paused_) {
      anchor_pts_ = wall_clock_locked(now);
      anchor_mono_ = now;
    }
    speed_ = speed;
  }

  void set_audio_delay_us(int64_t delay_us) override
  {
    std::lock_guard<std::mutex> l(m_);
    delay_ = delay_us;
  }

  int64_t clock_us() override
  {
    std::lock_guard<std::mutex> l(m_);
    return clock_locked(mono_us());
  }

  Decision schedule_frame(int64_t pts_us, int64_t duration_us, int64_t now, int64_t *at) override
  {
    std::lock_guard<std::mutex> l(m_);
    // Frames decoded from the key frame before the start or seek target
    // are dropped at once, also while paused (the decoder has to run
    // through them to reach the target).
    if (start_ != kNoPts && pts_us + std::max<int64_t>(duration_us, 1) <= start_) {
      *at = now;
      return Decision::Drop;
    }
    if (paused_) {
      *at = now + 10000;
      return Decision::Wait;
    }
    int64_t c = clock_locked(now);
    if (c == kNoPts) {
      if (audio_) {
        // Waiting for the first audio sample to play.
        *at = now + 5000;
        return Decision::Wait;
      }
      anchored_ = true;
      anchor_pts_ = pts_us;
      anchor_mono_ = now;
      *at = now;
      return Decision::Release;
    }
    if (pts_us <= c + 2000) {
      if (c - pts_us > std::max<int64_t>(duration_us, 1000))
        stats_.frames_late++;
      stats_.av_drift_ms = (c - pts_us) / 1000.0;
      *at = now;
      return Decision::Release;
    }
    *at = now + static_cast<int64_t>((pts_us - c) / speed_);
    return Decision::Wait;
  }

  void frame_released(int64_t, int64_t, bool dropped) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (dropped)
      stats_.frames_dropped++;
    else
      stats_.frames_released++;
  }

  void set_display_refresh(double) override {}

  SyncStats stats() override
  {
    std::lock_guard<std::mutex> l(m_);
    return stats_;
  }

 private:
  int64_t wall_clock_locked(int64_t now) const
  {
    if (!anchored_)
      return kNoPts;
    if (paused_)
      return frozen_;
    return anchor_pts_ + static_cast<int64_t>((now - anchor_mono_) * speed_);
  }

  int64_t clock_locked(int64_t now)
  {
    if (audio_) {
      int64_t p, m;
      if (audio_->clock(&p, &m))
        return p + (paused_ ? 0 : (now - m)) - delay_;
      return kNoPts;
    }
    return wall_clock_locked(now);
  }

  std::mutex m_;
  AudioOut *audio_ = nullptr;
  bool paused_ = true;
  bool anchored_ = false;
  double speed_ = 1.0;
  int64_t delay_ = 0;
  int64_t start_ = kNoPts;
  int64_t anchor_pts_ = 0, anchor_mono_ = 0;
  int64_t frozen_ = kNoPts;
  SyncStats stats_;
};

}  // namespace

std::unique_ptr<AvSync> create_av_sync()
{
  MAML_LOGW("sync", "FAKE A/V sync (not in this build)");
  return std::make_unique<StubAvSync>();
}

}  // namespace maml
