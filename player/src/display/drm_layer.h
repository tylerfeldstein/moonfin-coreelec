// SPDX-License-Identifier: GPL-2.0-or-later
//
// The DRM calls the player makes on the meson card (card0), shared by the
// video module (Dolby Vision CRTC properties) and the display module (mode
// set, primary plane). One implementation talks to libdrm on the fd the
// player was given (never opening the device itself, moonfin_aml.h); the
// other is the fake layer used with MAML_FAKE_HW=1, which keeps the
// property values in memory, seeded with what the box showed in measurements on the box, and
// records every write to MAML_FAKE_HW_LOG.
//
// Ported from an earlier test program (proven on the box), which follows
// CoreELEC Kodi aml-5.15.196-22.0 @ 7f0e2c6a, xbmc/windowing/amlogic/
// AMLDisplay.cpp (Copyright (C) 2005-2018 Team Kodi, GPL-2.0-or-later):
// legacy drmModeObjectSetProperty for property writes (:684-730), string
// properties as a blob of the string (:820-838), the mode set as one atomic
// commit of connector CRTC_ID and FRAC_RATE_POLICY and CRTC MODE_ID and
// ACTIVE followed by the connector's UPDATE = 1 (:533-605, :879-956).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace maml {

enum class DrmObj { Crtc, Connector };

struct DrmMode {
  std::string name;  // as the connector names it ("2160p24hz", "1920x1080p120hz")
  int width = 0, height = 0;
  int refresh = 0;   // integer Hz; fractional rates are FRAC_RATE_POLICY 1 on the integer mode
  bool interlaced = false;
};

// The primary plane's state, saved before it is taken off the CRTC and put
// back by primary_restore (standalone only, never under a shell).
struct DrmPlaneState {
  bool valid = false;
  uint32_t plane_id = 0;
  uint32_t fb_id = 0;
  uint32_t crtc_id = 0;
  uint64_t src_x = 0, src_y = 0, src_w = 0, src_h = 0;  // 16.16 fixed point
  int64_t crtc_x = 0, crtc_y = 0;
  uint64_t crtc_w = 0, crtc_h = 0;
};

class DrmLayer {
 public:
  virtual ~DrmLayer() = default;

  // nullptr when fd < 0. With MAML_FAKE_HW=1 the fake layer (for any fd,
  // the real device is never touched); otherwise libdrm on fd. The fd is
  // never closed here.
  static std::unique_ptr<DrmLayer> create(int fd);

  // True when an HDMI connector and its CRTC were found.
  virtual bool ok() const = 0;
  virtual uint32_t crtc_id() const = 0;
  virtual uint32_t connector_id() const = 0;

  // Latest vblank sequence and its CLOCK_MONOTONIC timestamp in microseconds.
  virtual bool vblank(uint64_t *, int64_t *) { return false; }

  // Reads a property of the bound CRTC or connector by name.
  virtual bool get(DrmObj obj, const char *name, uint64_t *value) = 0;
  // Writes one (legacy drmModeObjectSetProperty). 0 or a negative errno.
  virtual int set(DrmObj obj, const char *name, uint64_t value) = 0;
  // String property: a blob of the string without NUL, set as the value.
  // The blobs are destroyed when the layer is destroyed (Kodi leaks them).
  virtual int set_string(DrmObj obj, const char *name, const std::string &value) = 0;

  // The connector's modes.
  virtual std::vector<DrmMode> modes() = 0;
  // Atomic mode set (ALLOW_MODESET) of the named mode with FRAC_RATE_POLICY
  // frac, then UPDATE = 1. 0 or a negative errno.
  virtual int set_mode(const std::string &name, int frac) = 0;

  // The primary plane on the bound CRTC (false: none found).
  virtual bool primary_state(DrmPlaneState *out) = 0;
  // Takes the primary plane off the CRTC (FB_ID 0, CRTC_ID 0).
  virtual int primary_off(const DrmPlaneState &plane) = 0;
  // Puts a saved state back (FB_ID, CRTC_ID, SRC_*, CRTC_*).
  virtual int primary_restore(const DrmPlaneState &plane) = 0;

  // -1 when the property is missing.
  long get_long(DrmObj obj, const char *name)
  {
    uint64_t v = 0;
    return get(obj, name, &v) ? static_cast<long>(v) : -1;
  }
};

// Mode names as the meson driver and /sys/class/display/mode spell them.
// Parses "2160p24hz", "1080i50hz", "smpte24hz", "1920x1080p120hz".
bool parse_mode_name(const std::string &name, DrmMode *out);

// ---- fake layer controls, for tests and the fake video decoder (src/video).
// Every function is a no-op unless hw::fake().
namespace fake_kms {
// Puts the fake card back to the box's idle state ("saved" lines:
// dv_enable 0, dv_ll_policy 0, dv_policy 1, dv_mode 5, enable_hdr10plus 1,
// hdr_policy 1, force_output 0, FRAC_RATE_POLICY 0, hdr_cap 58, dv_cap 46,
// the 24 modes of disp_cap, primary plane 31 with fb 154).
void reset();
// Overrides a property value (for example hdr_cap for a sink with HDR10+).
void set_value(DrmObj obj, const char *name, uint64_t value);
uint64_t value(DrmObj obj, const char *name);
// The fake decoder reports its first shown frame and its close, so the
// fake card answers dv_status/dv_video_on as the box did (both 1 while a DV
// video plays, cleared 200 ms after codec_close; "after 204 ms").
// signal: "dv", "hdr10", "hlg" or "sdr".
void video_started(const std::string &signal);
void video_stopped();
}  // namespace fake_kms

}  // namespace maml
