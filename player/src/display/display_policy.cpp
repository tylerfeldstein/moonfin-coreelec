// SPDX-License-Identifier: GPL-2.0-or-later
//
// Mode choice and video placement. The rules are in display_policy.h. The
// axis computation is the one an earlier test program (fit_axis) proved on
// the box, after Kodi's SetVideoRect (CoreELEC Kodi
// aml-5.15.196-22.0 @ 7f0e2c6a AMLCodec.cpp:3516-3757, Copyright (C)
// 2005-2018 Team Kodi, GPL-2.0-or-later).
#include "display_policy.h"

#include <cmath>
#include <cstdio>

namespace maml {

namespace {

const DrmMode *find(const std::vector<DrmMode> &modes, int height, int width, int hz)
{
  for (const DrmMode &m : modes)
    if (!m.interlaced && m.height == height && m.width == width && m.refresh == hz)
      return &m;
  return nullptr;
}

}  // namespace

double mode_refresh_hz(const std::string &name, int frac)
{
  DrmMode m;
  if (!parse_mode_name(name, &m))
    return 0;
  return frac ? m.refresh * 1000.0 / 1001.0 : m.refresh;
}

ModeChoice choose_mode(double fps, bool dolby_vision, const std::string &current, int current_frac,
                       const std::string &menu, const std::vector<DrmMode> &modes)
{
  ModeChoice c;
  c.name = current;
  c.frac = current_frac;
  c.refresh_hz = mode_refresh_hz(current, current_frac);
  if (!(fps > 1.0)) {
    c.reason = "unknown frame rate";
    return c;
  }
  DrmMode base;
  if (!parse_mode_name(menu, &base) && !parse_mode_name(current, &base)) {
    c.reason = "cannot parse the menu mode";
    return c;
  }
  // 23.976 is 24000/1001: the integer rate is round(fps * 1.001) with
  // FRAC_RATE_POLICY 1 (0.1 % slower). A rate within 0.05 % of an integer is
  // that integer.
  int hz = static_cast<int>(std::lround(fps));
  int frac = std::fabs(fps - hz) > 0.0005 * fps ? 1 : 0;
  if (frac)
    hz = static_cast<int>(std::lround(fps * 1.001));

  const DrmMode *m = find(modes, base.height, base.width, hz);
  int mult = 1;
  if (!m && !dolby_vision) {
    for (mult = 2; hz * mult <= 60 && !m; mult++)
      m = find(modes, base.height, base.width, hz * mult);
    mult--;
  }
  if (!m) {
    char why[96];
    snprintf(why, sizeof(why), "no %dp mode at %d Hz%s", base.height, hz, dolby_vision ? " (Dolby Vision: no multiples)" : "");
    c.reason = why;
    return c;
  }
  c.name = m->name;
  c.frac = frac;
  c.refresh_hz = frac ? m->refresh * 1000.0 / 1001.0 : m->refresh;
  c.change = c.name != current || c.frac != current_frac;
  char why[96];
  snprintf(why, sizeof(why), "%.3f fps -> %s frac %d%s", fps, c.name.c_str(), c.frac,
           mult > 1 ? " (integer multiple)" : "");
  c.reason = why;
  return c;
}

double display_aspect(int width, int height, AVRational sar)
{
  if (width <= 0 || height <= 0)
    return 16.0 / 9.0;
  double s = (sar.num > 0 && sar.den > 0) ? static_cast<double>(sar.num) / sar.den : 1.0;
  return width * s / height;
}

std::string fit_axis(int rx, int ry, int rw, int rh, double dar)
{
  int w = rw, h = rh;
  if (dar > 0 && rw > 0 && rh > 0) {
    if (dar > static_cast<double>(rw) / rh)
      h = static_cast<int>(std::lround(rw / dar));
    else
      w = static_cast<int>(std::lround(rh * dar));
  }
  if (w < 1)
    w = 1;
  if (h < 1)
    h = 1;
  int x = rx + (rw - w) / 2, y = ry + (rh - h) / 2;
  char axis[64];
  snprintf(axis, sizeof(axis), "%d %d %d %d", x, y, x + w - 1, y + h - 1);
  return axis;
}

}  // namespace maml
