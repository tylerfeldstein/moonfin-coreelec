// SPDX-License-Identifier: GPL-2.0-or-later
//
// The display: output mode and refresh rate, the video window (axis), and
// putting both back. Implemented in src/display. Reference: Kodi AMLDisplay.cpp and RendererAML.cpp (atomic mode set
// with FRAC_RATE_POLICY, UPDATE, settle time, axis at the source aspect).
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "common.h"
#include "hooks.h"
#include "media_types.h"

namespace maml {

struct DisplayInfo {
  std::string mode;     // /sys/class/display/mode, e.g. "2160p24hz"
  double refresh_hz = 0;
  int width = 0, height = 0;  // output pixels of the current mode
};

// Created and opened by the core at every maml_open, before the video
// module opens, and restored and closed at maml_stop after the video module
// closed. The core calls open, restore, close and info; the video module
// calls set_mode_for_video, set_rect, set_source_aspect and info. The
// implementation serializes them itself (thread-safe).
class Display {
 public:
  virtual ~Display() = default;

  // Saves what it may change later (mode, FRAC_RATE_POLICY, axis,
  // screen_mode, primary plane state). ctx.drm_fd may be -1: then every
  // DRM write is skipped and the method returns kOk.
  virtual int open(const ModuleContext &ctx) = 0;

  // Switches the output to the title's rate (23.976 and 24 kept apart) and
  // HDR signalling, and waits for HDMI to settle. Called by the video module
  // when it knows the title's rate (normally at its first frame). Honors
  // ctx.options->match_refresh. Returns kOk or MAML_ERR_DEVICE.
  virtual int set_mode_for_video(const VideoInfo &video) = 0;

  // The UI's rectangle for the video, in output pixels (maml_set_video_rect
  // reaches it through VideoOut::set_rect). The display fits the source
  // aspect inside it through /sys/class/video/axis.
  // w or h 0: full screen. May come before the video starts; the
  // rectangle is kept and applied when it does.
  virtual int set_rect(int x, int y, int w, int h) = 0;
  // The source size and sample aspect the rectangle has to fit (from the
  // video module once it knows the decoded size).
  virtual void set_source_aspect(int width, int height, AVRational sample_aspect) = 0;

  // Puts back the menu mode (ctx.options->menu_mode, SDR, frac 0) and every
  // value open() saved. Called by the core at maml_stop after the video
  // module closed. Safe to call when nothing was changed.
  virtual int restore() = 0;

  // In place of restore() when a title has played to its end: the output stays
  // in the title's mode, so that another title with the same rate (trailers
  // before a film) starts without a mode set and without the settle. Then
  // comes either reuse(), with the next title's context, or restore(). False
  // when nothing was changed or HDR is signalled: restore() at once.
  virtual bool keep_mode() { return false; }
  virtual void reuse(const ModuleContext &) {}

  // False while HDMI hot plug reads low: the TV left the input, the receiver
  // switched away, or the cable is out. The kernel then turns the output off
  // and ends the Dolby Vision signalling by itself. True without DRM.
  virtual bool sink_present() = 0;

  // The sink is back: commits the title's mode again, so HDMI retrains with
  // its HDR signalling (the kernel only enables the last mode). Does not wait
  // for HDMI to settle; the core does (settle_ms). Returns MAML_ERR_DEVICE
  // while the connector does not offer the mode yet, so the caller can retry.
  virtual int reapply_mode() = 0;
  virtual int settle_ms() const = 0;

  virtual DisplayInfo info() = 0;

  // Last call; after restore().
  virtual void close() = 0;
};

// Defined by the implementation in src/display.
std::unique_ptr<Display> create_display();

}  // namespace maml
