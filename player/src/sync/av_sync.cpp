// SPDX-License-Identifier: GPL-2.0-or-later
//
// AvSync (src/internal/av_sync.h): the playback clock and when each
// video frame goes back to the display.
//
// The behaviour is CoreELEC Kodi's for passthrough audio (SYNC_DISCON), from
// branch aml-5.15.196-22.0, commit 7f0e2c6a2566d85625fd295bf7135baa0db3dd01:
//   xbmc/cores/VideoPlayer/DVDClock.cpp (ErrorAdjust, Discontinuity)
//   xbmc/cores/VideoPlayer/VideoPlayerAudio.cpp (SYNC_DISCON, OutputPacket)
//   xbmc/cores/VideoPlayer/VideoRenderers/RenderManager.cpp
//     (PrepareNextRender, CalcReleaseLead)
//   xbmc/cores/VideoPlayer/VideoRenderers/HwDecRender/RendererAML.cpp
//     (GetPresentLatency = 2)
//   Copyright (C) 2005-2018 Team Kodi, https://kodi.tv
//   SPDX-License-Identifier: GPL-2.0-or-later
// No Kodi code is copied; the logic is re-implemented from the reference.
//
// How it works:
// - The master clock runs on CLOCK_MONOTONIC from an anchor (pts, mono) at
//   the playback speed. It is the picture's clock: the media time that
//   should be on screen now.
// - Audio is never resampled (an HDMI bitstream cannot be). The audio
//   clock (AudioOut::clock, the sample at the DAC) minus the user audio
//   delay is compared with the master clock. The errors are averaged over
//   a short window (the ALSA pointer moves in steps). Then, as Kodi's
//   ErrorAdjust with a vsync-locked clock: audio more than 20 ms ahead moves
//   the master clock one frame forward, more than 27 ms behind one frame
//   back; more than 100 ms either way, or the first audio reading after a
//   reset, resume, track switch or mode switch, moves it exactly onto the
//   audio clock (Discontinuity). An HDMI sink whose clock drifts against
//   the CPU's is followed by an occasional one-frame step; a sink that
//   glitches (mode switch re-train) is followed by one re-anchor.
// - Without audio (no track, failed device, speed other than 1.0) the first
//   frame released after a reset anchors the master clock.
// - A frame is released when the master clock plus the release lead
//   reaches its pts, within half a vsync (the frame lands on the vsync
//   nearest its time). The lead is the time from QBUF to light: two vsyncs
//   by default (Kodi's present latency 2 on this renderer), overridable by
//   MAML_SYNC_LEAD_US for calibration on the box. A frame later than 0.98
//   of a frame is dropped (Kodi's PrepareNextRender), except the first one
//   after an anchor and one in every kMaxDrops.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <mutex>

#include "audio_out.h"
#include "av_sync.h"
#include "common.h"
#include "log.h"

namespace maml {
namespace {

const char *TAG = "sync";

constexpr int64_t kAheadStepUs = 20000;     // audio ahead of the picture: step the clock forward
constexpr int64_t kBehindStepUs = -27000;   // audio behind the picture: step it back
constexpr int64_t kJumpUs = 100000;         // re-anchor exactly
constexpr int64_t kWindowUs = 100000;       // averaging window of the audio error
constexpr int kWindowSamples = 5;
constexpr int64_t kSampleEveryUs = 2000;
constexpr int64_t kSettleUs = 200000;       // no correction this long after one
constexpr int64_t kAudioWaitUs = 2000000;   // playing without an audio clock this long: run from video
constexpr int kMaxDrops = 8;

class AmlAvSync final : public AvSync {
 public:
  AmlAvSync()
  {
    if (const char *e = getenv("MAML_SYNC_LEAD_US"))
      lead_override_us_ = atoll(e);
  }

  void set_audio(AudioOut *audio) override
  {
    std::lock_guard<std::mutex> l(m_);
    audio_ = audio;
    need_anchor_ = true;
    audio_wait_since_ = kNoPts;
    clear_window_locked();
  }

  void reset(int64_t start_pts_us) override
  {
    std::lock_guard<std::mutex> l(m_);
    anchored_ = false;
    need_anchor_ = true;
    start_ = start_pts_us;
    frozen_ = kNoPts;
    first_after_anchor_ = true;
    drops_in_row_ = 0;
    audio_wait_since_ = kNoPts;
    clear_window_locked();
  }

  void set_paused(bool paused) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (paused == paused_)
      return;
    int64_t now = mono_us();
    if (paused) {
      frozen_ = anchored_ ? master_locked(now) : kNoPts;
    } else {
      if (anchored_ && frozen_ != kNoPts) {
        anchor_pts_ = frozen_;
        anchor_mono_ = now;
      }
      frozen_ = kNoPts;
      // The audio output resumes a moment later; take its clock again.
      need_anchor_ = true;
      audio_wait_since_ = kNoPts;
      clear_window_locked();
    }
    paused_ = paused;
  }

  void set_speed(double speed) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (speed <= 0)
      return;
    int64_t now = mono_us();
    if (anchored_ && !paused_) {
      anchor_pts_ = master_locked(now);
      anchor_mono_ = now;
    }
    speed_ = speed;
    need_anchor_ = true;
    clear_window_locked();
  }

  void set_audio_delay_us(int64_t delay_us) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (delay_us == delay_)
      return;
    delay_ = delay_us;
    need_anchor_ = true;  // the picture side moves by the change at once
    clear_window_locked();
  }

  int64_t clock_us() override
  {
    std::lock_guard<std::mutex> l(m_);
    int64_t now = mono_us();
    follow_audio_locked(now);
    return anchored_ ? master_locked(now) : kNoPts;
  }

  Decision schedule_frame(int64_t pts, int64_t dur, int64_t now, int64_t *at) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (dur > 0)
      frame_us_ = dur;
    // Decoded from the key frame before the start or seek target: drop at
    // once, also while paused (the decoder runs through them).
    if (start_ != kNoPts && pts + std::max<int64_t>(dur, 1) <= start_) {
      *at = now;
      return Decision::Drop;
    }
    if (paused_) {
      *at = now + 10000;
      return Decision::Wait;
    }
    follow_audio_locked(now);
    if (!anchored_) {
      if (audio_) {
        if (audio_wait_since_ == kNoPts)
          audio_wait_since_ = now;
        if (now - audio_wait_since_ < kAudioWaitUs) {
          *at = now + 5000;
          return Decision::Wait;
        }
        MAML_LOGW(TAG, "no audio clock after %lld ms of play: the picture runs on its own until it comes",
                  static_cast<long long>((now - audio_wait_since_) / 1000));
      }
      // Anchor on this frame, shown one lead from now.
      anchor_locked(pts - static_cast<int64_t>(lead_locked() * speed_), now, "first frame");
      // Audio that turns up later takes the clock over.
      if (audio_)
        need_anchor_ = true;
    }
    int64_t lead = lead_locked();
    int64_t half = vsync_locked() / 2;
    int64_t c = master_locked(now);
    // Positive: the frame should already be on screen.
    int64_t late = c + static_cast<int64_t>(lead * speed_) - pts;
    if (late < -half * speed_) {
      *at = now + static_cast<int64_t>((-late - half * speed_) / speed_);
      return Decision::Wait;
    }
    int64_t fdur = std::max<int64_t>(frame_us_, 1);
    if (late > fdur * 98 / 100 && !first_after_anchor_ && drops_in_row_ < kMaxDrops) {
      drops_in_row_++;
      *at = now;
      return Decision::Drop;
    }
    if (late > fdur)
      stats_.frames_late++;
    drops_in_row_ = 0;
    first_after_anchor_ = false;
    *at = now - static_cast<int64_t>(late / speed_);
    return Decision::Release;
  }

  void frame_released(int64_t pts, int64_t mono, bool dropped) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (dropped) {
      // Frames before the start or seek target were never due: counted
      // apart, so frames_dropped means frames the viewer missed.
      if (start_ != kNoPts && pts + std::max<int64_t>(frame_us_, 1) <= start_)
        stats_.frames_skipped++;
      else
        stats_.frames_dropped++;
      return;
    }
    stats_.frames_released++;
    if (!anchored_)
      return;
    // Error of what is on screen against what is heard, at the moment the
    // frame lights up: positive means the picture is late.
    int64_t shown = mono + lead_locked();
    int64_t heard = master_locked(shown) + (have_err_ ? last_err_ : 0);
    stats_.av_drift_ms = static_cast<double>(heard - pts) / 1000.0;
  }

  void set_display_refresh(double hz) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (hz == refresh_)
      return;
    refresh_ = hz;
    // A mode switch re-trains HDMI and the sink may lose audio for a
    // moment: take the audio clock again.
    need_anchor_ = true;
    clear_window_locked();
    MAML_LOGI(TAG, "display refresh %.3f Hz, release lead %lld us", hz, static_cast<long long>(lead_locked()));
  }

  SyncStats stats() override
  {
    std::lock_guard<std::mutex> l(m_);
    return stats_;
  }

 private:
  int64_t master_locked(int64_t now) const
  {
    if (!anchored_)
      return kNoPts;
    if (paused_)
      return frozen_ != kNoPts ? frozen_ : anchor_pts_;
    return anchor_pts_ + static_cast<int64_t>(static_cast<double>(now - anchor_mono_) * speed_);
  }

  int64_t vsync_locked() const
  {
    if (refresh_ > 1)
      return static_cast<int64_t>(1e6 / refresh_);
    return std::max<int64_t>(frame_us_, 1000);
  }

  int64_t lead_locked() const
  {
    if (lead_override_us_ >= 0)
      return lead_override_us_;
    return 2 * vsync_locked();
  }

  void anchor_locked(int64_t pts, int64_t now, const char *why)
  {
    anchored_ = true;
    anchor_pts_ = pts;
    anchor_mono_ = now;
    if (paused_)
      frozen_ = pts;
    need_anchor_ = false;
    first_after_anchor_ = true;
    last_correction_ = now;
    stats_.reanchors++;
    clear_window_locked();
    MAML_LOGD(TAG, "anchor (%s): %lld us", why, static_cast<long long>(pts));
  }

  void clear_window_locked()
  {
    win_sum_ = 0;
    win_n_ = 0;
    win_start_ = kNoPts;
  }

  // Reads the audio clock and moves the master clock onto it as Kodi's
  // SYNC_DISCON path does.
  void follow_audio_locked(int64_t now)
  {
    if (!audio_ || paused_ || speed_ != 1.0)
      return;
    if (now - last_sample_ < kSampleEveryUs && !need_anchor_)
      return;
    int64_t apts, amono;
    if (!audio_->clock(&apts, &amono))
      return;
    last_sample_ = now;
    int64_t heard = apts + (now - amono);  // audio at the DAC now
    int64_t target = heard - delay_;       // picture time that matches it
    if (!anchored_ || need_anchor_) {
      bool was = anchored_;
      int64_t before = was ? master_locked(now) : kNoPts;
      anchor_locked(target, now, was ? "audio handover" : "audio");
      if (was)
        MAML_LOGI(TAG, "re-anchored on the audio clock: moved %lld ms", static_cast<long long>((target - before) / 1000));
      last_err_ = 0;
      have_err_ = true;
      return;
    }
    int64_t err = target - master_locked(now);
    if (win_start_ == kNoPts)
      win_start_ = now;
    win_sum_ += err;
    win_n_++;
    if (win_n_ < kWindowSamples || now - win_start_ < kWindowUs)
      return;
    int64_t avg = win_sum_ / win_n_;
    clear_window_locked();
    last_err_ = avg;
    have_err_ = true;
    if (now - last_correction_ < kSettleUs)
      return;
    int64_t step = 0;
    if (avg > kJumpUs || avg < -kJumpUs) {
      step = avg;
      stats_.reanchors++;
      MAML_LOGI(TAG, "audio clock %+lld ms from the picture: re-anchored", static_cast<long long>(avg / 1000));
    } else if (avg > kAheadStepUs) {
      step = frame_us_;
    } else if (avg < kBehindStepUs) {
      step = -frame_us_;
    }
    if (step) {
      anchor_pts_ += step;
      last_err_ = avg - step;
      last_correction_ = now;
      steps_++;
      MAML_LOGD(TAG, "audio error %+lld us: clock moved %+lld us (%llu corrections)", static_cast<long long>(avg),
                static_cast<long long>(step), static_cast<unsigned long long>(steps_));
    }
  }

  std::mutex m_;
  AudioOut *audio_ = nullptr;
  bool paused_ = true;
  double speed_ = 1.0;
  int64_t delay_ = 0;
  int64_t start_ = kNoPts;
  double refresh_ = 0;
  int64_t frame_us_ = 41708;
  int64_t lead_override_us_ = -1;

  bool anchored_ = false;
  bool need_anchor_ = true;
  int64_t anchor_pts_ = 0, anchor_mono_ = 0;
  int64_t frozen_ = kNoPts;
  bool first_after_anchor_ = true;
  int drops_in_row_ = 0;
  int64_t audio_wait_since_ = kNoPts;

  int64_t win_sum_ = 0;
  int win_n_ = 0;
  int64_t win_start_ = kNoPts;
  int64_t last_sample_ = 0;
  int64_t last_correction_ = 0;
  int64_t last_err_ = 0;
  bool have_err_ = false;
  uint64_t steps_ = 0;

  SyncStats stats_;
};

}  // namespace

std::unique_ptr<AvSync> create_av_sync()
{
  return std::make_unique<AmlAvSync>();
}

}  // namespace maml
