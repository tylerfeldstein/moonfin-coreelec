// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test fake: a stand-in for this module, kept in test/ so the
// core tests do not depend on the real module (which needs the box).
// The library itself builds the module from src/; this file is linked only
// into the tests.
#include <mutex>
#include <string>

extern "C" {
#include <libavutil/rational.h>
}

#include "display.h"
#include "hw.h"
#include "json.h"
#include "log.h"

namespace maml {
namespace {

static std::string read_mode()
{
  std::string m;
  return hw::read_text("/sys/class/display/mode", &m) ? m : "";
}

class StubDisplay final : public Display {
 public:
  int open(const ModuleContext &ctx) override
  {
    std::lock_guard<std::mutex> l(m_);
    ctx_ = ctx;
    mode_found_ = read_mode();
    MAML_LOGI("display", "FAKE open: drm fd %d, shell owns DRM %d, mode %s, menu mode %s", ctx.drm_fd,
              ctx.shell_owns_drm, mode_found_.empty() ? "?" : mode_found_.c_str(),
              ctx.options ? ctx.options->menu_mode.c_str() : "?");
    if (ctx_.hooks)
      ctx_.hooks->update_output("display_mode", json_quote(mode_found_.empty() ? "unknown" : mode_found_));
    return kOk;
  }

  int set_mode_for_video(const VideoInfo &v) override
  {
    std::lock_guard<std::mutex> l(m_);
    double fps = v.frame_rate.den ? av_q2d(v.frame_rate) : 0;
    MAML_LOGI("display", "FAKE would set the output to %dx%d at %.3f Hz (%s); nothing written", v.width, v.height,
              fps, hdr_type_name(v.hdr));
    return kOk;
  }

  int set_rect(int x, int y, int w, int h) override
  {
    std::lock_guard<std::mutex> l(m_);
    MAML_LOGI("display", "FAKE rect %d,%d %dx%d (not applied)", x, y, w, h);
    if (ctx_.hooks)
      ctx_.hooks->update_output("rect", "[" + std::to_string(x) + "," + std::to_string(y) + "," +
                                            std::to_string(w) + "," + std::to_string(h) + "]");
    return kOk;
  }

  void set_source_aspect(int, int, AVRational) override {}

  int restore() override
  {
    MAML_LOGI("display", "FAKE restore (nothing was changed)");
    return kOk;
  }

  bool sink_present() override { return true; }
  int reapply_mode() override { return kOk; }
  int settle_ms() const override { return 0; }

  DisplayInfo info() override
  {
    DisplayInfo d;
    d.mode = read_mode();
    return d;
  }

  void close() override {}

 private:
  std::mutex m_;
  ModuleContext ctx_;
  std::string mode_found_;
};

}  // namespace

std::unique_ptr<Display> create_display()
{
  return std::make_unique<StubDisplay>();
}

}  // namespace maml
