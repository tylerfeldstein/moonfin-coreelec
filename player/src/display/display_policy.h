// SPDX-License-Identifier: GPL-2.0-or-later
//
// The display module's decisions, as pure functions (unit-tested without
// hardware): which output mode a title gets, and where the video goes on
// the screen.
#pragma once

#include <string>
#include <vector>

extern "C" {
#include <libavutil/rational.h>
}

#include "drm_layer.h"

namespace maml {

struct ModeChoice {
  bool change = false;   // false: keep the current mode
  std::string name;      // "2160p24hz"
  int frac = 0;          // FRAC_RATE_POLICY: 1 for 23.976, 29.97, 59.94
  double refresh_hz = 0; // the output rate that results (23.976 for 2160p24hz frac 1)
  std::string reason;    // for the log
};

// The output mode for a title at fps (from the stream header; 0 = unknown).
//   - The resolution stays the menu mode's (2160p on the box): 1080p and
//     smaller sources are scaled up by the video layer, where every
//     source played at 2160p. 23.976 and 24 are kept apart: the same mode
//     name with FRAC_RATE_POLICY 1 or 0 ("2160p24hz frac 1" for 23.976,
//     "frac 0" at 24.000).
//   - The exact rate is used when the connector offers it at that
//     resolution. Otherwise, for titles that are not Dolby Vision, the
//     lowest integer multiple up to 60 Hz (25 -> 50, 29.97 -> 59.94);
//     Kodi does not allow multiples for Dolby Vision (WinSystemAmlogic.cpp
//     :529-535). Otherwise the mode stays as it is.
//   - Unknown rate: the mode stays.
// current: the mode now (/sys/class/display/mode); menu: the menu mode.
ModeChoice choose_mode(double fps, bool dolby_vision, const std::string &current, int current_frac,
                       const std::string &menu, const std::vector<DrmMode> &modes);

// The output refresh rate of a mode name with FRAC_RATE_POLICY frac.
double mode_refresh_hz(const std::string &name, int frac);

// Kodi SetVideoRect (AMLCodec.cpp:3516-3757) for a source of display aspect
// dar: the largest rectangle of that aspect centred in (x, y, w, h), as
// /sys/class/video/axis takes it, "x1 y1 x2 y2" with x2 and y2 inclusive.
// Measured: 3840x1604 in 3840x2160 gives "0 278 3839 1881".
std::string fit_axis(int x, int y, int w, int h, double dar);

// The display aspect of a source: width * sar / height (sar 0/x = 1).
double display_aspect(int width, int height, AVRational sar);

}  // namespace maml
