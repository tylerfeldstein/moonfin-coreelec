// SPDX-License-Identifier: GPL-2.0-or-later
//
// How modules talk back to the core, and the context every module gets at
// open. Implemented by the core (src/core); modules only call it.
#pragma once

#include <cstdint>
#include <string>

#include "media_types.h"

namespace maml {

class AvSync;
class Display;

// Every method is thread-safe and returns quickly (it queues work for the
// core's threads). Modules may call it from any thread, also from inside one
// of their own methods the core called: none of these calls back into a
// module or waits for a core lock that is held around a module call.
class PlayerHooks {
 public:
  virtual ~PlayerHooks() = default;

  // Merges one key of the "output" event. json_value is JSON text
  // ("\"2160p24hz\"", "3", "true", or an object). The core emits the merged
  // record when something changed, at most twice per second. Suggested keys:
  //   video: "decoder", "dv_inst_status", "dv_mode", "frames_decoded"
  //   display: "display_mode", "frac_rate_policy", "hdmi_hdr_status", "rect"
  //   audio: "audio_format" (e.g. "truehd-passthrough"), "audio_device",
  //          "passthrough" (bool), "audio_rate", "audio_channels", "underruns"
  //   sync: "frames_released", "frames_dropped", "frames_late", "av_drift_ms",
  //         "reanchors"
  virtual void update_output(const std::string &key, const std::string &json_value) = 0;

  // The video module learned more than the header said (FEL vs MEL from the
  // RPU, HDR10+ from SEI). The core stores it and re-emits the "video" event.
  virtual void update_video_info(const VideoInfo &info) = 0;

  // The video module handed a frame to the display (dropped = false) or
  // dropped it (QBUF with V4L2_BUF_FLAG_DONE, dropped = true). pts_us is the
  // frame's media time, mono_us the CLOCK_MONOTONIC time of the release. The
  // core uses it for the position while AvSync has no clock yet, and for
  // counters. Call it after AvSync::frame_released for the same frame.
  virtual void on_video_frame(int64_t pts_us, int64_t mono_us, bool dropped) = 0;

  // An error inside a module. recoverable = false: the core reports it, then
  // stops playback with state error. recoverable = true: reported only (for
  // example an audio device that failed: playback continues without audio).
  virtual void on_error(int code, const std::string &message, bool recoverable) = 0;

  // Emits a complete event object built by the module (must contain "type").
  // For event types the core does not build itself; the subtitle module
  // does not need it (the core turns SubtitleDec output into events).
  virtual void emit_event(const std::string &json) = 0;
};

// Given to every module's open() as a temporary: the module copies it. The
// pointers in it stay valid until the module's close() returned.
struct ModuleContext {
  // The DRM master fd of card0, or -1 (no DRM: tests and track dumps; the
  // video and display modules then skip every DRM write). Never closed by
  // a module.
  int drm_fd = -1;
  // True when the fd belongs to a running shell (flutter-pi). Then the
  // primary plane is never taken off the CRTC (moonfin_aml.h).
  bool shell_owns_drm = false;
  PlayerHooks *hooks = nullptr;
  AvSync *sync = nullptr;        // the one AvSync of this playback
  Display *display = nullptr;    // the one Display of this player
  const PlayerOptions *options = nullptr;  // valid while the module is open
};

}  // namespace maml
