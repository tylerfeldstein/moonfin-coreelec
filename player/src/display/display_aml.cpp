// SPDX-License-Identifier: GPL-2.0-or-later
//
// Display (src/internal/display.h) for the AM9 Pro: the output mode at the
// title's exact rate, the video window through
// /sys/class/video/axis, and putting both back on stop.
//
// Ported from earlier test programs (proven on the box), which
// follow CoreELEC Kodi aml-5.15.196-22.0 @ 7f0e2c6a:
// xbmc/windowing/amlogic/AMLDisplay.cpp (mode set, :533-605, :879-956),
// WinSystemAmlogicGLESContext.cpp (a forced mode set on an HDR type change,
// :124-280) and AMLCodec.cpp SetVideoRect (:3516-3757). Copyright (C)
// 2005-2018 Team Kodi, https://kodi.tv, GPL-2.0-or-later.
//
// This program is free software; you can redistribute it and/or modify it
// under the terms of the GNU General Public License as published by the Free
// Software Foundation; either version 2 of the License, or (at your option)
// any later version.
//
// Environment: MAML_HDMI_SETTLE_MS (default 3000, a test player's --settle 3.0)
// is the time the TV gets after a mode set before the video is shown.
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

#include "av_sync.h"
#include "display.h"
#include "display_policy.h"
#include "drm_layer.h"
#include "hw.h"
#include "json.h"
#include "log.h"

namespace maml {
namespace {

constexpr const char *TAG = "display";
constexpr const char *kModePath = "/sys/class/display/mode";
constexpr const char *kAxisPath = "/sys/class/video/axis";
constexpr const char *kScreenModePath = "/sys/class/video/screen_mode";
constexpr const char *kHdrStatusPath = "/sys/class/amhdmitx/amhdmitx0/hdmi_hdr_status";
constexpr const char *kHpdPath = "/sys/class/amhdmitx/amhdmitx0/hpd_state";

int settle_ms()
{
  static const int v = [] {
    const char *e = getenv("MAML_HDMI_SETTLE_MS");
    int ms = e && *e ? atoi(e) : 3000;
    return ms < 0 ? 0 : ms;
  }();
  return v;
}

std::string read_mode()
{
  std::string m;
  return hw::read_text(kModePath, &m) ? m : "";
}

class AmlDisplay final : public Display {
 public:
  ~AmlDisplay() override { close(); }

  int open(const ModuleContext &ctx) override
  {
    std::lock_guard<std::mutex> l(m_);
    ctx_ = ctx;
    drm_ = DrmLayer::create(ctx.drm_fd);
    if (drm_ && !drm_->ok()) {
      MAML_LOGW(TAG, "no HDMI connector or CRTC on fd %d: no mode switching", ctx.drm_fd);
      drm_.reset();
    }
    found_mode_ = read_mode();
    cur_mode_ = found_mode_;
    found_frac_ = drm_ ? static_cast<int>(drm_->get_long(DrmObj::Connector, "FRAC_RATE_POLICY")) : 0;
    if (found_frac_ < 0)
      found_frac_ = 0;
    cur_frac_ = found_frac_;
    // The UI's rectangles are in the output pixels of the mode the shell
    // runs in (moonfin_aml.h: MOONFIN_OUTPUT_SIZE, 3840x2160). Taken from the
    // mode found at open; a later mode of another size scales them.
    DrmMode dm;
    if (parse_mode_name(found_mode_, &dm)) {
      ref_w_ = dm.width;
      ref_h_ = dm.height;
    }
    changed_mode_ = false;
    signalled_hdr_ = false;
    primary_saved_ = DrmPlaneState{};
    primary_off_ = false;
    have_source_ = false;
    have_video_ = false;
    video_mode_done_ = false;
    last_axis_.clear();
    MAML_LOGI(TAG, "open: drm fd %d (%s), shell owns DRM %d, mode %s frac %d, menu mode %s", ctx.drm_fd,
              drm_ ? (hw::fake() ? "fake" : "libdrm") : "none", ctx.shell_owns_drm,
              found_mode_.empty() ? "?" : found_mode_.c_str(), found_frac_, menu_mode().c_str());
    publish_locked();
    return kOk;
  }

  int set_mode_for_video(const VideoInfo &v) override { return apply_mode(v, true, false); }

  bool sink_present() override
  {
    {
      std::lock_guard<std::mutex> l(m_);
      if (!drm_)
        return true;
    }
    int64_t hpd = 1;
    return !hw::read_int(kHpdPath, &hpd) || hpd != 0;
  }

  int reapply_mode() override
  {
    VideoInfo v;
    {
      std::lock_guard<std::mutex> l(m_);
      if (!drm_ || !have_video_)
        return kOk;
      if (drm_->modes().empty())
        return MAML_ERR_DEVICE;  // the EDID is not read yet
      v = video_;
    }
    return apply_mode(v, false, true);
  }

  int settle_ms() const override { return maml::settle_ms(); }

  // force: commit even when nothing differs from the last mode set, and
  // leave the settle to the caller (reapply_mode).
  int apply_mode(const VideoInfo &v, bool report, bool force)
  {
    int rc = kOk;
    std::string target;
    int frac = 0;
    double hz = 0;
    {
      std::lock_guard<std::mutex> l(m_);
      video_ = v;
      have_video_ = true;
      double fps = v.frame_rate.num > 0 && v.frame_rate.den > 0 ? av_q2d(v.frame_rate) : 0;
      bool dv = v.hdr == HdrType::DolbyVision;
      bool hdr = v.hdr != HdrType::Sdr;
      bool match = !ctx_.options || ctx_.options->match_refresh;
      if (!drm_) {
        MAML_LOGI(TAG, "no DRM: output stays %s (title %.3f fps, %s)", cur_mode_.c_str(), fps, hdr_type_name(v.hdr));
        return kOk;
      }
      ModeChoice c;
      double now = mode_refresh_hz(cur_mode_, cur_frac_);
      if (match && reused_ && !hdr && std::fabs(fps / now - 1) < (v.uneven_rate ? 0.1 : 0.002)) {
        // Follows another title. No mode fits an uneven rate better, and 24
        // in 23.976 repeats a picture every 40 s: not worth a black screen.
        c.name = cur_mode_;
        c.frac = cur_frac_;
        c.refresh_hz = now;
        c.reason = "the last title's mode will do";
      } else if (match) {
        c = choose_mode(fps, dv, cur_mode_, cur_frac_, menu_mode(), drm_->modes());
      } else {
        c.name = cur_mode_;
        c.frac = cur_frac_;
        c.refresh_hz = mode_refresh_hz(cur_mode_, cur_frac_);
        c.reason = "match_refresh off";
      }
      // Kodi forces a mode set when the HDR type changes so HDMI retrains
      // (WinSystemAmlogicGLESContext.cpp:124-280): an HDR or DV title
      // re-commits the mode even when the rate already matches.
      bool commit = c.change || (hdr && !signalled_hdr_) || force;
      int64_t hpd = 1;
      if (hw::read_int(kHpdPath, &hpd) && hpd == 0) {
        MAML_LOGW(TAG, "no display on HDMI: the mode is set when it comes back");
        commit = false;
        rc = force ? MAML_ERR_DEVICE : kOk;
      }
      MAML_LOGI(TAG, "title %.3f fps %s: %s; %s", fps, hdr_type_name(v.hdr), c.reason.c_str(),
                commit ? (c.change ? "switching" : "re-committing for the HDR change") : "no mode set");
      if (commit && !c.name.empty()) {
        int r = drm_->set_mode(c.name, c.frac);
        if (r != 0) {
          MAML_LOGE(TAG, "mode set %s frac %d failed (%d); playing in %s", c.name.c_str(), c.frac, r,
                    cur_mode_.c_str());
          rc = force ? MAML_ERR_DEVICE : kOk;
          if (report && ctx_.hooks)
            ctx_.hooks->on_error(MAML_ERR_DEVICE, "display mode switch to " + c.name + " failed", true);
        } else {
          target = c.name;
          frac = c.frac;
          hz = c.refresh_hz;
          changed_mode_ = true;
          if (hdr)
            signalled_hdr_ = true;
        }
      } else {
        hz = c.refresh_hz;
      }
    }
    if (!target.empty() && !force)
      settle(target);
    std::lock_guard<std::mutex> l(m_);
    if (!target.empty()) {
      cur_mode_ = read_mode();
      if (cur_mode_.empty())
        cur_mode_ = target;
      cur_frac_ = frac;
    }
    if (ctx_.sync && hz > 0)
      ctx_.sync->set_display_refresh(hz);
    // The window goes in after the mode and the settle, before the video
    // layer is shown.
    video_mode_done_ = true;
    apply_axis_locked();
    // Standalone only (amlplay, its own DRM master fd): with no GUI the
    // fbdev console buffer covers the video, so the primary plane comes off
    // the CRTC (a test player). Never under a shell (moonfin_aml.h), whose next
    // commit would put it back anyway.
    if (drm_ && !ctx_.shell_owns_drm && !primary_off_) {
      if (drm_->primary_state(&primary_saved_) && primary_saved_.crtc_id && primary_saved_.fb_id) {
        if (drm_->primary_off(primary_saved_) == 0)
          primary_off_ = true;
      }
    }
    publish_locked();
    return rc;
  }

  int set_rect(int x, int y, int w, int h) override
  {
    std::lock_guard<std::mutex> l(m_);
    if (w <= 0 || h <= 0) {
      rect_set_ = false;
    } else {
      rect_set_ = true;
      rect_[0] = x;
      rect_[1] = y;
      rect_[2] = w;
      rect_[3] = h;
    }
    if (ctx_.hooks)
      ctx_.hooks->update_output("rect", rect_set_ ? "[" + std::to_string(x) + "," + std::to_string(y) + "," +
                                                        std::to_string(w) + "," + std::to_string(h) + "]"
                                                  : std::string("null"));
    apply_axis_locked();
    return kOk;
  }

  void set_source_aspect(int width, int height, AVRational sar) override
  {
    std::lock_guard<std::mutex> l(m_);
    src_w_ = width;
    src_h_ = height;
    sar_ = sar;
    have_source_ = width > 0 && height > 0;
    apply_axis_locked();
  }

  int restore() override
  {
    std::lock_guard<std::mutex> l(m_);
    int rc = kOk;
    int64_t hpd = 1;
    if (drm_ && (changed_mode_ || signalled_hdr_)) {
      // Back to the menu mode, SDR, frac 0: the commit
      // also ends the HDR/DV signalling.
      std::string menu = menu_mode();
      bool offered = false;
      for (const DrmMode &m : drm_->modes())
        offered = offered || m.name == menu;
      if (hw::read_int(kHpdPath, &hpd) && hpd == 0)
        offered = true;  // no display, no list: the menu mode goes in for when it is back
      std::string name = offered ? menu : found_mode_;
      int frac = offered ? 0 : found_frac_;
      if (name.empty() || drm_->set_mode(name, frac) != 0) {
        MAML_LOGE(TAG, "restore of %s frac %d failed%s", name.c_str(), frac,
                  hw::read_int(kHpdPath, &hpd) && hpd == 0 ? " (no display on HDMI)" : "");
        rc = MAML_ERR_DEVICE;
      } else {
        wait_mode_locked(name, 2000);
        cur_mode_ = read_mode();
        cur_frac_ = frac;
        if (ctx_.sync)
          ctx_.sync->set_display_refresh(mode_refresh_hz(name, frac));
      }
    }
    if (primary_off_ && drm_) {
      drm_->primary_restore(primary_saved_);
      primary_off_ = false;
    }
    int failed = sysfs_.restore_all();
    if (failed)
      MAML_LOGW(TAG, "%d sysfs values could not be put back", failed);
    last_axis_.clear();
    video_mode_done_ = false;
    changed_mode_ = false;
    signalled_hdr_ = false;
    have_video_ = false;
    MAML_LOGI(TAG, "restored: mode %s frac %d", cur_mode_.c_str(), cur_frac_);
    publish_locked();
    return rc;
  }

  bool keep_mode() override
  {
    std::lock_guard<std::mutex> l(m_);
    if (!drm_ || !changed_mode_ || signalled_hdr_ || primary_off_)
      return false;
    ctx_.sync = nullptr;  // closed before the next title opens
    have_source_ = false;
    have_video_ = false;
    video_mode_done_ = false;
    rect_set_ = false;
    last_axis_.clear();
    MAML_LOGI(TAG, "kept: mode %s frac %d", cur_mode_.c_str(), cur_frac_);
    return true;
  }

  void reuse(const ModuleContext &ctx) override
  {
    std::lock_guard<std::mutex> l(m_);
    ctx_ = ctx;
    reused_ = true;
    publish_locked();
  }

  DisplayInfo info() override
  {
    std::lock_guard<std::mutex> l(m_);
    DisplayInfo i;
    i.mode = cur_mode_;
    i.refresh_hz = mode_refresh_hz(cur_mode_, cur_frac_);
    DrmMode dm;
    if (parse_mode_name(cur_mode_, &dm)) {
      i.width = dm.width;
      i.height = dm.height;
    }
    return i;
  }

  void close() override
  {
    std::lock_guard<std::mutex> l(m_);
    drm_.reset();
  }

 private:
  std::string menu_mode() const
  {
    return ctx_.options && !ctx_.options->menu_mode.empty() ? ctx_.options->menu_mode : "2160p60hz";
  }

  // HDMI settle: the mode reads back in sysfs, then the TV gets
  // MAML_HDMI_SETTLE_MS before anything is shown (a test player --settle 3.0;
  // Kodi's videoscreen.delayrefreshchange on the box). Runs without the
  // lock so set_rect and info stay responsive.
  void settle(const std::string &target)
  {
    auto t0 = std::chrono::steady_clock::now();
    while (read_mode() != target && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2))
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::string m = read_mode();
    int64_t hpd = 1;
    if (hw::read_int(kHpdPath, &hpd) && hpd == 0)
      MAML_LOGW(TAG, "HDMI hot plug reads 0 after the mode set (sink off or switching)");
    MAML_LOGI(TAG, "display mode now %s; settling %d ms", m.c_str(), maml::settle_ms());
    std::this_thread::sleep_for(std::chrono::milliseconds(maml::settle_ms()));
  }

  void wait_mode_locked(const std::string &target, int ms)
  {
    auto t0 = std::chrono::steady_clock::now();
    while (read_mode() != target && std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(ms))
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  // The video window: the UI's rectangle (or the whole output) with the
  // source aspect kept, in the pixels of the current mode.
  void apply_axis_locked()
  {
    // Before the video's mode is set the rectangle is only kept: the axis
    // is written for the mode the video plays in.
    if (!have_source_ || !video_mode_done_)
      return;
    DrmMode dm;
    int mw = 3840, mh = 2160;
    if (parse_mode_name(cur_mode_, &dm)) {
      mw = dm.width;
      mh = dm.height;
    }
    int x = 0, y = 0, w = mw, h = mh;
    if (rect_set_) {
      x = static_cast<int>(static_cast<int64_t>(rect_[0]) * mw / ref_w_);
      y = static_cast<int>(static_cast<int64_t>(rect_[1]) * mh / ref_h_);
      w = static_cast<int>(static_cast<int64_t>(rect_[2]) * mw / ref_w_);
      h = static_cast<int>(static_cast<int64_t>(rect_[3]) * mh / ref_h_);
    }
    std::string axis = fit_axis(x, y, w, h, display_aspect(src_w_, src_h_, sar_));
    if (axis == last_axis_)
      return;
    sysfs_.write(kAxisPath, axis);
    sysfs_.write(kScreenModePath, "1");
    MAML_LOGI(TAG, "video rect %s: axis %s", rect_set_ ? "from the UI" : "full screen", axis.c_str());
    last_axis_ = axis;
    if (ctx_.hooks)
      ctx_.hooks->update_output("axis", json_quote(axis));
  }

  void publish_locked()
  {
    if (!ctx_.hooks)
      return;
    ctx_.hooks->update_output("display_mode", json_quote(cur_mode_.empty() ? "unknown" : cur_mode_));
    ctx_.hooks->update_output("frac_rate_policy", std::to_string(cur_frac_));
    std::string hdr;
    if (hw::read_text(kHdrStatusPath, &hdr))
      ctx_.hooks->update_output("hdmi_hdr_status", json_quote(hdr));
  }

  std::mutex m_;
  ModuleContext ctx_;
  std::unique_ptr<DrmLayer> drm_;
  hw::SysfsSaver sysfs_;
  std::string found_mode_, cur_mode_;
  int found_frac_ = 0, cur_frac_ = 0;
  int ref_w_ = 3840, ref_h_ = 2160;
  bool changed_mode_ = false;
  bool reused_ = false;  // took over the mode of the title before
  bool signalled_hdr_ = false;
  VideoInfo video_;  // what the mode was last set for (reapply_mode)
  bool have_video_ = false;
  DrmPlaneState primary_saved_;
  bool primary_off_ = false;
  bool rect_set_ = false;
  int rect_[4] = {0, 0, 0, 0};
  bool have_source_ = false;
  bool video_mode_done_ = false;
  int src_w_ = 0, src_h_ = 0;
  AVRational sar_{0, 1};
  std::string last_axis_;
};

}  // namespace

std::unique_ptr<Display> create_display() { return std::make_unique<AmlDisplay>(); }

}  // namespace maml
