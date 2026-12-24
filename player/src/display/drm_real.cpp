// SPDX-License-Identifier: GPL-2.0-or-later
//
// DrmLayer on libdrm (the box). Ported from an earlier test program Drm struct,
// which follows CoreELEC Kodi aml-5.15.196-22.0 @ 7f0e2c6a
// xbmc/windowing/amlogic/AMLDisplay.cpp (Copyright (C) 2005-2018 Team Kodi,
// https://kodi.tv, GPL-2.0-or-later). Line references are to that commit.
//
// This program is free software; you can redistribute it and/or modify it
// under the terms of the GNU General Public License as published by the Free
// Software Foundation; either version 2 of the License, or (at your option)
// any later version.
#include <cerrno>
#include <cinttypes>
#include <cstring>
#include <map>
#include <mutex>

extern "C" {
#include <xf86drm.h>
#include <xf86drmMode.h>
}

#include "drm_layer.h"
#include "hw.h"
#include "log.h"

namespace maml {

namespace {

constexpr const char *TAG = "drm";

class RealDrmLayer final : public DrmLayer {
 public:
  explicit RealDrmLayer(int fd) : fd_(fd)
  {
    // Client caps belong to the open file. A shell's fd has both already;
    // amlplay's fd may not. Setting them again is harmless.
    drmSetClientCap(fd_, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
    drmSetClientCap(fd_, DRM_CLIENT_CAP_ATOMIC, 1);
    find_outputs();
  }

  ~RealDrmLayer() override
  {
    for (uint32_t b : blobs_)
      drmModeDestroyPropertyBlob(fd_, b);
  }

  bool ok() const override { return connector_ && crtc_; }
  uint32_t crtc_id() const override { return crtc_; }
  uint32_t connector_id() const override { return connector_; }

  bool vblank(uint64_t *sequence, int64_t *timestamp_us) override
  {
    uint64_t seq = 0, timestamp_ns = 0;
    if (!crtc_ || drmCrtcGetSequence(fd_, crtc_, &seq, &timestamp_ns) != 0 || timestamp_ns == 0)
      return false;
    *sequence = seq;
    *timestamp_us = static_cast<int64_t>(timestamp_ns / 1000);
    return true;
  }

  bool get(DrmObj obj, const char *name, uint64_t *value) override
  {
    std::lock_guard<std::mutex> l(m_);
    uint32_t pid;
    return find_prop(object(obj), type(obj), name, &pid, value);
  }

  int set(DrmObj obj, const char *name, uint64_t value) override
  {
    std::lock_guard<std::mutex> l(m_);
    return set_locked(obj, name, value);
  }

  int set_string(DrmObj obj, const char *name, const std::string &value) override
  {
    std::lock_guard<std::mutex> l(m_);
    uint32_t blob = 0;
    if (drmModeCreatePropertyBlob(fd_, value.data(), value.size(), &blob)) {
      int e = errno;
      MAML_LOGE(TAG, "create blob for %s \"%s\": %s", name, value.c_str(), strerror(e));
      return -e;
    }
    blobs_.push_back(blob);
    MAML_LOGI(TAG, "%s <- \"%s\" (blob %u)", name, value.c_str(), blob);
    return set_locked(obj, name, blob);
  }

  std::vector<DrmMode> modes() override
  {
    std::lock_guard<std::mutex> l(m_);
    std::vector<DrmMode> out;
    drmModeConnectorPtr c = drmModeGetConnector(fd_, connector_);
    if (!c)
      return out;
    // Without a display the connector still lists a default mode or two.
    for (int i = 0; i < (c->connection == DRM_MODE_DISCONNECTED ? 0 : c->count_modes); i++) {
      DrmMode m;
      if (!parse_mode_name(c->modes[i].name, &m)) {
        m.name = c->modes[i].name;
        m.width = c->modes[i].hdisplay;
        m.height = c->modes[i].vdisplay;
        m.refresh = static_cast<int>(c->modes[i].vrefresh);
        m.interlaced = (c->modes[i].flags & DRM_MODE_FLAG_INTERLACE) != 0;
      }
      out.push_back(m);
    }
    remember_locked(c);
    drmModeFreeConnector(c);
    return out;
  }

  // AMLDisplay.cpp:533-605 and 879-956.
  int set_mode(const std::string &name, int frac) override
  {
    std::lock_guard<std::mutex> l(m_);
    drmModeConnectorPtr c = drmModeGetConnector(fd_, connector_);
    if (!c)
      return -ENODEV;
    drmModeModeInfo mode{};
    bool found = false;
    for (int i = 0; i < c->count_modes && !found; i++) {
      if (strcasecmp(c->modes[i].name, name.c_str()) == 0) {
        mode = c->modes[i];
        found = true;
      }
    }
    remember_locked(c);
    drmModeFreeConnector(c);
    // Without a display the connector lists none of them, but the menu mode
    // still has to go back in so the output comes up in it later.
    for (size_t i = 0; i < seen_.size() && !found; i++) {
      if (strcasecmp(seen_[i].name, name.c_str()) == 0) {
        mode = seen_[i];
        found = true;
        MAML_LOGW(TAG, "mode %s is not offered now (no display?): using the one seen before", name.c_str());
      }
    }
    if (!found) {
      MAML_LOGE(TAG, "mode %s not offered by the connector (%zu modes seen)", name.c_str(), seen_.size());
      return -EINVAL;
    }
    uint32_t blob = 0;
    if (drmModeCreatePropertyBlob(fd_, &mode, sizeof(mode), &blob))
      return -errno;
    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    uint32_t pid;
    uint64_t v;
    if (find_prop(connector_, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", &pid, &v))
      drmModeAtomicAddProperty(req, connector_, pid, crtc_);
    if (find_prop(connector_, DRM_MODE_OBJECT_CONNECTOR, "FRAC_RATE_POLICY", &pid, &v))
      drmModeAtomicAddProperty(req, connector_, pid, static_cast<uint64_t>(frac));
    if (find_prop(crtc_, DRM_MODE_OBJECT_CRTC, "MODE_ID", &pid, &v))
      drmModeAtomicAddProperty(req, crtc_, pid, blob);
    if (find_prop(crtc_, DRM_MODE_OBJECT_CRTC, "ACTIVE", &pid, &v))
      drmModeAtomicAddProperty(req, crtc_, pid, 1);
    int r = drmModeAtomicCommit(fd_, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
    int err = errno;
    drmModeAtomicFree(req);
    drmModeDestroyPropertyBlob(fd_, blob);
    MAML_LOGI(TAG, "mode %s frac %d commit -> %d%s%s", name.c_str(), frac, r, r ? " " : "", r ? strerror(err) : "");
    if (r)
      return -err;
    // A forced switch (AMLDisplay.cpp:594-595).
    set_locked(DrmObj::Connector, "UPDATE", 1);
    return 0;
  }

  bool primary_state(DrmPlaneState *out) override
  {
    std::lock_guard<std::mutex> l(m_);
    *out = DrmPlaneState{};
    drmModePlaneResPtr pr = drmModeGetPlaneResources(fd_);
    if (!pr)
      return false;
    for (uint32_t i = 0; i < pr->count_planes && !out->valid; i++) {
      drmModePlanePtr pl = drmModeGetPlane(fd_, pr->planes[i]);
      if (!pl)
        continue;
      uint32_t pid;
      uint64_t type = 0;
      if (pl->crtc_id == crtc_ && find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, "type", &pid, &type) &&
          type == DRM_PLANE_TYPE_PRIMARY) {
        out->valid = true;
        out->plane_id = pl->plane_id;
        out->fb_id = pl->fb_id;
        out->crtc_id = pl->crtc_id;
        uint64_t v = 0;
        auto rd = [&](const char *n, uint64_t def) {
          return find_prop(pl->plane_id, DRM_MODE_OBJECT_PLANE, n, &pid, &v) ? v : def;
        };
        out->src_x = rd("SRC_X", 0);
        out->src_y = rd("SRC_Y", 0);
        out->src_w = rd("SRC_W", 0);
        out->src_h = rd("SRC_H", 0);
        out->crtc_x = static_cast<int64_t>(rd("CRTC_X", 0));
        out->crtc_y = static_cast<int64_t>(rd("CRTC_Y", 0));
        out->crtc_w = rd("CRTC_W", 0);
        out->crtc_h = rd("CRTC_H", 0);
      }
      drmModeFreePlane(pl);
    }
    drmModeFreePlaneResources(pr);
    return out->valid;
  }

  // a test player disable_primary: with no GUI the fbdev console buffer (opaque
  // black) sits over the video. Only ever done for a standalone player.
  int primary_off(const DrmPlaneState &p) override
  {
    std::lock_guard<std::mutex> l(m_);
    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    add_plane(req, p.plane_id, "FB_ID", 0);
    add_plane(req, p.plane_id, "CRTC_ID", 0);
    int r = drmModeAtomicCommit(fd_, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
    int err = errno;
    drmModeAtomicFree(req);
    MAML_LOGI(TAG, "primary plane %u (fb %u) off the crtc -> %d%s%s", p.plane_id, p.fb_id, r, r ? " " : "",
              r ? strerror(err) : "");
    return r ? -err : 0;
  }

  int primary_restore(const DrmPlaneState &p) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (!p.valid)
      return 0;
    drmModeAtomicReqPtr req = drmModeAtomicAlloc();
    add_plane(req, p.plane_id, "FB_ID", p.fb_id);
    add_plane(req, p.plane_id, "CRTC_ID", p.crtc_id);
    add_plane(req, p.plane_id, "SRC_X", p.src_x);
    add_plane(req, p.plane_id, "SRC_Y", p.src_y);
    add_plane(req, p.plane_id, "SRC_W", p.src_w);
    add_plane(req, p.plane_id, "SRC_H", p.src_h);
    add_plane(req, p.plane_id, "CRTC_X", static_cast<uint64_t>(p.crtc_x));
    add_plane(req, p.plane_id, "CRTC_Y", static_cast<uint64_t>(p.crtc_y));
    add_plane(req, p.plane_id, "CRTC_W", p.crtc_w);
    add_plane(req, p.plane_id, "CRTC_H", p.crtc_h);
    int r = drmModeAtomicCommit(fd_, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
    int err = errno;
    drmModeAtomicFree(req);
    MAML_LOGI(TAG, "primary plane %u back on crtc %u with fb %u -> %d%s%s", p.plane_id, p.crtc_id, p.fb_id, r,
              r ? " " : "", r ? strerror(err) : "");
    return r ? -err : 0;
  }

 private:
  uint32_t object(DrmObj o) const { return o == DrmObj::Crtc ? crtc_ : connector_; }
  static uint32_t type(DrmObj o) { return o == DrmObj::Crtc ? DRM_MODE_OBJECT_CRTC : DRM_MODE_OBJECT_CONNECTOR; }

  void add_plane(drmModeAtomicReqPtr req, uint32_t plane, const char *name, uint64_t value)
  {
    uint32_t pid;
    uint64_t v;
    if (find_prop(plane, DRM_MODE_OBJECT_PLANE, name, &pid, &v))
      drmModeAtomicAddProperty(req, plane, pid, value);
  }

  int set_locked(DrmObj obj, const char *name, uint64_t value)
  {
    uint32_t pid;
    uint64_t old = 0;
    if (!find_prop(object(obj), type(obj), name, &pid, &old)) {
      MAML_LOGW(TAG, "property %s not found", name);
      return -ENOENT;
    }
    int r = drmModeObjectSetProperty(fd_, object(obj), type(obj), pid, value);
    int err = errno;
    MAML_LOGI(TAG, "set %s = %" PRIu64 " (was %" PRIu64 ") -> %d%s%s", name, value, old, r, r ? " " : "",
              r ? strerror(err) : "");
    return r ? -err : 0;
  }

  // Property ids are runtime values: looked
  // up by name every time, as a test player does; the value comes with it.
  bool find_prop(uint32_t obj, uint32_t type, const char *name, uint32_t *prop_id, uint64_t *value)
  {
    drmModeObjectPropertiesPtr props = drmModeObjectGetProperties(fd_, obj, type);
    if (!props)
      return false;
    bool found = false;
    for (uint32_t i = 0; i < props->count_props && !found; i++) {
      drmModePropertyPtr p = drmModeGetProperty(fd_, props->props[i]);
      if (!p)
        continue;
      if (strcasecmp(p->name, name) == 0) {
        *prop_id = p->prop_id;
        *value = props->prop_values[i];
        found = true;
      }
      drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
    return found;
  }

  // AMLDisplay.cpp:274-289 and 368-386: the first HDMI-A connector, its
  // encoder's CRTC, else the first CRTC (:557-563).
  void find_outputs()
  {
    drmModeResPtr res = drmModeGetResources(fd_);
    if (!res) {
      MAML_LOGE(TAG, "drmModeGetResources failed on fd %d: %s", fd_, strerror(errno));
      return;
    }
    for (int i = 0; i < res->count_connectors && !connector_; i++) {
      drmModeConnectorPtr c = drmModeGetConnector(fd_, res->connectors[i]);
      if (!c)
        continue;
      if (c->connector_type == DRM_MODE_CONNECTOR_HDMIA) {
        connector_ = c->connector_id;
        if (c->encoder_id) {
          drmModeEncoderPtr e = drmModeGetEncoder(fd_, c->encoder_id);
          if (e) {
            crtc_ = e->crtc_id;
            drmModeFreeEncoder(e);
          }
        }
        MAML_LOGI(TAG, "connector %u HDMI-A connection=%d modes=%d encoder=%u", c->connector_id, c->connection,
                  c->count_modes, c->encoder_id);
      }
      drmModeFreeConnector(c);
    }
    if (!crtc_ && res->count_crtcs > 0)
      crtc_ = res->crtcs[0];
    drmModeFreeResources(res);
    MAML_LOGI(TAG, "crtc %u", crtc_);
  }

  int fd_;
  std::mutex m_;
  uint32_t connector_ = 0, crtc_ = 0;
  // Every mode the connector has listed since open. Added to, never
  // replaced: without a display it lists a few default modes.
  void remember_locked(const drmModeConnector *c)
  {
    for (int i = 0; i < c->count_modes; i++) {
      bool have = false;
      for (const drmModeModeInfo &m : seen_)
        have = have || strcasecmp(m.name, c->modes[i].name) == 0;
      if (!have)
        seen_.push_back(c->modes[i]);
    }
  }

  std::vector<drmModeModeInfo> seen_;
  std::vector<uint32_t> blobs_;
};

}  // namespace

std::unique_ptr<DrmLayer> create_fake_drm_layer();  // drm_fake.cpp

std::unique_ptr<DrmLayer> DrmLayer::create(int fd)
{
  if (fd < 0)
    return nullptr;
  if (hw::fake())
    return create_fake_drm_layer();
  return std::make_unique<RealDrmLayer>(fd);
}

bool parse_mode_name(const std::string &name, DrmMode *out)
{
  DrmMode m;
  m.name = name;
  const char *s = name.c_str();
  int w = 0, h = 0, hz = 0;
  char kind = 0;
  if (sscanf(s, "%dx%d%c%dhz", &w, &h, &kind, &hz) == 4 && (kind == 'p' || kind == 'i')) {
    // "1920x1080p120hz"
  } else if (sscanf(s, "smpte%dhz", &hz) == 1) {
    w = 4096;
    h = 2160;
    kind = 'p';
  } else if (sscanf(s, "%d%c%dhz", &h, &kind, &hz) == 3 && (kind == 'p' || kind == 'i')) {
    switch (h) {
    case 2160: w = 3840; break;
    case 1080: w = 1920; break;
    case 720: w = 1280; break;
    case 576: w = 720; break;
    case 480: w = 720; break;
    default: w = h * 16 / 9; break;
    }
  } else {
    return false;
  }
  m.width = w;
  m.height = h;
  m.refresh = hz;
  m.interlaced = kind == 'i';
  *out = m;
  return true;
}

}  // namespace maml
