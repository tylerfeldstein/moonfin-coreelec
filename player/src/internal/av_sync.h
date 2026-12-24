// SPDX-License-Identifier: GPL-2.0-or-later
//
// A/V sync: the playback clock, and when each video frame is released.
// Implemented in src/sync. Audio is the master clock : the clock follows AudioOut::clock while audio plays, and the
// monotonic clock when there is no audio (no track, audio failed, speed not
// 1.0). The video module asks schedule_frame for every frame it dequeued from
// /dev/video10 and hands the frame back (QBUF) at the time it is given; this
// is the only A/V sync control, as with Kodi's freerun + tsync 0 (Kodi
// reference b, VideoPlayer's DVDClock/ErrorAdjust).
#pragma once

#include <cstdint>
#include <memory>

#include "common.h"

namespace maml {

class AudioOut;

struct SyncStats {
  uint64_t frames_released = 0;
  uint64_t frames_dropped = 0;  // dropped late (a sync failure the viewer can see)
  uint64_t frames_skipped = 0;  // decoded from the key frame before a start or seek target and never due
  uint64_t frames_late = 0;     // released after their time by more than one frame
  uint64_t reanchors = 0;
  double av_drift_ms = 0;    // last measured video release error against the clock
};

// Every method is thread-safe: the core calls the control methods from its
// control thread, the video module calls schedule_frame/frame_released from
// its pacing thread, the core reads clock_us from any thread.
class AvSync {
 public:
  virtual ~AvSync() = default;

  // ---- core
  // The audio output used as master, or nullptr for none. Called after the
  // audio module opened, after it closed (nullptr), and on track switches.
  // The AudioOut stays valid until the next set_audio call.
  virtual void set_audio(AudioOut *audio) = 0;
  // Forget every anchor: called at open and after every flush (seek, track
  // switch). Until the first audio sample plays or the first frame is
  // released, clock_us() returns kNoPts. start_pts_us is the media time the
  // core asked for (open position or seek target); frames before it may be
  // dropped quickly (decoded from the previous key frame).
  virtual void reset(int64_t start_pts_us) = 0;
  // Paused: the clock stops, schedule_frame answers Wait. The core pauses
  // the outputs at the same time.
  virtual void set_paused(bool paused) = 0;
  // Speed other than 1.0: the core keeps audio out (set_audio(nullptr)) and
  // the clock runs from the monotonic clock at this rate.
  virtual void set_speed(double speed) = 0;
  // Positive: audio is heard later than the picture by this much, i.e.
  // video frames are released this much later than the audio clock says.
  virtual void set_audio_delay_us(int64_t delay_us) = 0;
  // The media time being presented now (picture side, after the audio
  // delay), or kNoPts before the first anchor. Drives the position event.
  virtual int64_t clock_us() = 0;

  // ---- video module
  enum class Decision {
    Wait,     // not yet: ask again at *at_mono_us (or sooner)
    Release,  // hand it back to the display now (QBUF)
    Drop,     // too late: hand it back with V4L2_BUF_FLAG_DONE
  };
  // pts_us: the frame's media time; duration_us: one frame at the stream
  // rate; now_mono_us: mono_us() when asking. *at_mono_us: for Wait, when to
  // ask again; for Release, the intended display time (may be in the past).
  virtual Decision schedule_frame(int64_t pts_us, int64_t duration_us, int64_t now_mono_us,
                                  int64_t *at_mono_us) = 0;
  // After the QBUF: the time it happened and whether it was a drop. With no
  // audio the first release after reset() anchors the clock.
  virtual void frame_released(int64_t pts_us, int64_t mono_us, bool dropped) = 0;
  // ---- display module
  // The output's refresh rate after a mode switch (0 = unknown). Called by
  // the display module (ctx.sync) after every mode set and at restore. Lets
  // the sync logic align releases to vsync (Kodi's ArmVsyncWait/
  // PublishPresentStep).
  virtual void set_display_refresh(double hz) = 0;

  virtual SyncStats stats() = 0;
};

// Defined by the implementation in src/sync.
std::unique_ptr<AvSync> create_av_sync();

}  // namespace maml
