// SPDX-License-Identifier: GPL-2.0-or-later
//
// The fake DRM layer (MAML_FAKE_HW=1). One fake card per process: the video
// and display modules each make a DrmLayer, and both see the same property
// values, as on the box. Seeded with the box's idle state measured
// (read from its
// sysfs and DRM properties), and it records every write as one JSON line under
// component "drm" in MAML_FAKE_HW_LOG:
//   {"op":"set","obj":"crtc","name":"dv_enable","value":1,"old":0}
//   {"op":"set_string","obj":"crtc","name":"dv_debug","value":"enable_fel 1","blob":182}
//   {"op":"modeset","mode":"2160p24hz","frac":1,"result":0}
//   {"op":"primary_off","plane":31,"fb":154} / {"op":"primary_restore",...}
// A mode set also writes the mode name to the fake /sys/class/display/mode,
// as the kernel does.
#include <cerrno>
#include <cstdio>
#include <map>
#include <mutex>

#include "common.h"
#include "drm_layer.h"
#include "hw.h"
#include "json.h"
#include "log.h"

namespace maml {

namespace {

constexpr uint32_t kCrtc = 76;       // as modetest lists it
constexpr uint32_t kConnector = 116;
constexpr uint32_t kPrimaryPlane = 31;
constexpr uint32_t kConsoleFb = 154;  // the fbdev buffer found on plane 31
constexpr int64_t kDvClearUs = 200000;

struct FakeCard {
  std::mutex m;
  bool seeded = false;
  std::map<std::string, uint64_t> crtc, conn;
  std::map<uint64_t, std::string> blobs;
  uint64_t next_blob = 182;
  DrmPlaneState primary;
  std::vector<DrmMode> modes;
  // For the final dump: the current mode and the last dv_debug switches.
  std::string mode = "2160p60hz";
  std::string fel = "enable_fel 0", mel = "enable_mel 0";
  // dv_status / dv_video_on emulation
  bool video_on = false;
  int64_t video_off_at = 0;
};

FakeCard &card()
{
  static FakeCard c;
  return c;
}

// What the kernel itself changes in sysfs (not a write by the player, so it
// is not recorded as one).
void kernel_write(const std::string &abs_path, const std::string &value)
{
  FILE *f = fopen(hw::sys_path(abs_path).c_str(), "w");
  if (!f)
    return;
  fputs(value.c_str(), f);
  fputc('\n', f);
  fclose(f);
}

const char *obj_name(DrmObj o) { return o == DrmObj::Crtc ? "crtc" : "connector"; }

std::string fields(const JsonObject &o)
{
  std::string s = o.str();
  return s.substr(1, s.size() - 2);
}

std::string final_fields();

void seed_locked(FakeCard &c)
{
  c.crtc = {{"dv_enable", 0},        {"dv_ll_policy", 0}, {"dv_policy", 1},   {"dv_mode", 5},
            {"enable_hdr10plus", 1}, {"hdr_policy", 1},   {"force_output", 0}, {"dv_status", 0},
            {"dv_video_on", 0},      {"dv_debug", 0},     {"EOTF", 0},         {"ACTIVE", 1},
            {"MODE_ID", 0}};
  c.conn = {{"CRTC_ID", kCrtc}, {"FRAC_RATE_POLICY", 0}, {"UPDATE", 0},
            {"hdr_cap", 58},    {"dv_cap", 46},          {"hdmi_hdr_status", 6}};
  c.blobs.clear();
  c.next_blob = 182;
  c.primary = DrmPlaneState{};
  c.primary.valid = true;
  c.primary.plane_id = kPrimaryPlane;
  c.primary.fb_id = kConsoleFb;
  c.primary.crtc_id = kCrtc;
  c.primary.src_w = 1920ull << 16;
  c.primary.src_h = 1080ull << 16;
  c.primary.crtc_w = 1920;
  c.primary.crtc_h = 1080;
  // "disp_cap" with a TV on behind a receiver.
  static const char *const kModes[] = {"2160p60hz", "2160p50hz", "smpte60hz", "smpte50hz", "1080p60hz",
                                       "1080p50hz", "720p60hz",  "720p50hz",  "1080i60hz", "1080i50hz",
                                       "480p60hz",  "576p50hz",  "1080p24hz", "1080p25hz", "1080p30hz",
                                       "2160p24hz", "2160p25hz", "2160p30hz", "smpte24hz", "smpte25hz",
                                       "smpte30hz", "1920x1080p120hz", "1920x1080p100hz"};
  c.modes.clear();
  for (const char *n : kModes) {
    DrmMode m;
    if (parse_mode_name(n, &m))
      c.modes.push_back(m);
  }
  c.video_on = false;
  c.video_off_at = 0;
  c.mode = "2160p60hz";
  c.fel = "enable_fel 0";
  c.mel = "enable_mel 0";
  c.seeded = true;
  hw::fake_add_final_dump("drm", final_fields);
}

FakeCard &seeded()
{
  FakeCard &c = card();
  if (!c.seeded)
    seed_locked(c);
  return c;
}

// The card as the player left it: every property, the mode, the primary
// plane and the last dv_debug FEL/MEL switches.
std::string final_fields()
{
  FakeCard &c = card();
  std::lock_guard<std::mutex> l(c.m);
  JsonObject crtc, conn;
  for (const auto &kv : c.crtc)
    crtc.add(kv.first.c_str(), static_cast<int64_t>(kv.second));
  for (const auto &kv : c.conn)
    conn.add(kv.first.c_str(), static_cast<int64_t>(kv.second));
  JsonObject o;
  o.add("mode", c.mode).add("frac", static_cast<int64_t>(c.conn["FRAC_RATE_POLICY"]));
  o.add_raw("crtc", crtc.str()).add_raw("connector", conn.str());
  o.add("primary_fb", static_cast<int64_t>(c.primary.fb_id)).add("primary_crtc", static_cast<int64_t>(c.primary.crtc_id));
  o.add("dv_debug_fel", c.fel).add("dv_debug_mel", c.mel);
  return fields(o);
}

// dv_status and dv_video_on follow the fake decoder.
void update_dv_locked(FakeCard &c)
{
  // In the kernel this happens in the vsync work (none without a display),
  // and only while dv_enable is 1.
  int64_t hpd = 1;
  if ((hw::read_int("/sys/class/amhdmitx/amhdmitx0/hpd_state", &hpd) && hpd == 0) || c.crtc["dv_enable"] != 1)
    return;
  if (!c.video_on && !c.video_off_at && (c.crtc["dv_status"] || c.crtc["dv_video_on"]))
    c.video_off_at = mono_us();  // left over from an earlier title
  if (!c.video_on && c.video_off_at && mono_us() - c.video_off_at >= kDvClearUs) {
    c.crtc["dv_status"] = 0;
    c.crtc["dv_video_on"] = 0;
    c.video_off_at = 0;
  }
}

class FakeDrmLayer final : public DrmLayer {
 public:
  FakeDrmLayer()
  {
    std::lock_guard<std::mutex> l(card().m);
    seeded();
  }

  bool ok() const override { return true; }
  uint32_t crtc_id() const override { return kCrtc; }
  uint32_t connector_id() const override { return kConnector; }

  bool get(DrmObj obj, const char *name, uint64_t *value) override
  {
    FakeCard &c = card();
    std::lock_guard<std::mutex> l(c.m);
    seeded();
    update_dv_locked(c);
    auto &map = obj == DrmObj::Crtc ? c.crtc : c.conn;
    auto it = map.find(name);
    if (it == map.end())
      return false;
    *value = it->second;
    return true;
  }

  int set(DrmObj obj, const char *name, uint64_t value) override
  {
    FakeCard &c = card();
    std::lock_guard<std::mutex> l(c.m);
    seeded();
    return set_locked(c, obj, name, value, nullptr);
  }

  int set_string(DrmObj obj, const char *name, const std::string &value) override
  {
    FakeCard &c = card();
    std::lock_guard<std::mutex> l(c.m);
    seeded();
    uint64_t blob = c.next_blob++;
    c.blobs[blob] = value;
    if (value.rfind("enable_fel", 0) == 0)
      c.fel = value;
    else if (value.rfind("enable_mel", 0) == 0)
      c.mel = value;
    return set_locked(c, obj, name, blob, &value);
  }

  std::vector<DrmMode> modes() override
  {
    std::lock_guard<std::mutex> l(card().m);
    int64_t hpd = 1;
    if (hw::read_int("/sys/class/amhdmitx/amhdmitx0/hpd_state", &hpd) && hpd == 0)
      return {};  // as the real connector: no display, no modes
    return seeded().modes;
  }

  int set_mode(const std::string &name, int frac) override
  {
    FakeCard &c = card();
    std::lock_guard<std::mutex> l(c.m);
    seeded();
    bool found = false;
    for (const DrmMode &m : c.modes)
      found = found || m.name == name;
    int r = found ? 0 : -EINVAL;
    hw::fake_record("drm", fields(JsonObject().add("op", "modeset").add("mode", name).add("frac", frac).add("result", r)));
    MAML_LOGI("drm", "FAKE mode %s frac %d -> %d", name.c_str(), frac, r);
    if (r)
      return r;
    c.conn["FRAC_RATE_POLICY"] = static_cast<uint64_t>(frac);
    c.crtc["MODE_ID"]++;
    c.mode = name;
    kernel_write("/sys/class/display/mode", name);
    set_locked(c, DrmObj::Connector, "UPDATE", 1, nullptr);
    return 0;
  }

  bool primary_state(DrmPlaneState *out) override
  {
    std::lock_guard<std::mutex> l(card().m);
    *out = seeded().primary;
    return true;
  }

  int primary_off(const DrmPlaneState &p) override
  {
    FakeCard &c = card();
    std::lock_guard<std::mutex> l(c.m);
    hw::fake_record("drm", fields(JsonObject()
                                      .add("op", "primary_off")
                                      .add("plane", static_cast<int64_t>(p.plane_id))
                                      .add("fb", static_cast<int64_t>(c.primary.fb_id))));
    c.primary.fb_id = 0;
    c.primary.crtc_id = 0;
    return 0;
  }

  int primary_restore(const DrmPlaneState &p) override
  {
    FakeCard &c = card();
    std::lock_guard<std::mutex> l(c.m);
    hw::fake_record("drm", fields(JsonObject()
                                      .add("op", "primary_restore")
                                      .add("plane", static_cast<int64_t>(p.plane_id))
                                      .add("fb", static_cast<int64_t>(p.fb_id))
                                      .add("crtc", static_cast<int64_t>(p.crtc_id))));
    c.primary = p;
    return 0;
  }

 private:
  static int set_locked(FakeCard &c, DrmObj obj, const char *name, uint64_t value, const std::string *str)
  {
    auto &map = obj == DrmObj::Crtc ? c.crtc : c.conn;
    auto it = map.find(name);
    if (it == map.end()) {
      hw::fake_record("drm", fields(JsonObject().add("op", "set").add("obj", obj_name(obj)).add("name", name).add(
                                 "error", "no such property")));
      return -ENOENT;
    }
    uint64_t old = it->second;
    it->second = value;
    JsonObject o;
    if (str) {
      o.add("op", "set_string").add("obj", obj_name(obj)).add("name", name).add("value", *str).add(
          "blob", static_cast<int64_t>(value));
      MAML_LOGI("drm", "FAKE %s <- \"%s\" (blob %llu)", name, str->c_str(), static_cast<unsigned long long>(value));
    } else {
      o.add("op", "set")
          .add("obj", obj_name(obj))
          .add("name", name)
          .add("value", static_cast<int64_t>(value))
          .add("old", static_cast<int64_t>(old));
      MAML_LOGI("drm", "FAKE set %s = %llu (was %llu)", name, static_cast<unsigned long long>(value),
                static_cast<unsigned long long>(old));
    }
    hw::fake_record("drm", fields(o));
    return 0;
  }
};

}  // namespace

std::unique_ptr<DrmLayer> create_fake_drm_layer() { return std::make_unique<FakeDrmLayer>(); }

namespace fake_kms {

void reset()
{
  if (!hw::fake())
    return;
  std::lock_guard<std::mutex> l(card().m);
  seed_locked(card());
}

void set_value(DrmObj obj, const char *name, uint64_t value)
{
  if (!hw::fake())
    return;
  std::lock_guard<std::mutex> l(card().m);
  FakeCard &c = seeded();
  (obj == DrmObj::Crtc ? c.crtc : c.conn)[name] = value;
}

uint64_t value(DrmObj obj, const char *name)
{
  std::lock_guard<std::mutex> l(card().m);
  FakeCard &c = seeded();
  update_dv_locked(c);
  auto &map = obj == DrmObj::Crtc ? c.crtc : c.conn;
  auto it = map.find(name);
  return it == map.end() ? 0 : it->second;
}

// What the box showed while playing (samples): DV gives
// hdmi_hdr_status DolbyVision-Std and dv_inst_status "fmt DV"; HDR10 gives
// HDR10-GAMMA_ST2084 and no DV instance.
void video_started(const std::string &signal)
{
  if (!hw::fake())
    return;
  std::string hdmi = "SDR";
  {
    std::lock_guard<std::mutex> l(card().m);
    FakeCard &c = seeded();
    bool dv = c.crtc["dv_enable"] == 1 && signal == "dv";
    c.video_on = true;
    c.video_off_at = 0;
    if (dv) {
      c.crtc["dv_status"] = 1;
      c.crtc["dv_video_on"] = 1;
      hdmi = "DolbyVision-Std";
    } else if (signal == "hdr10" || signal == "dv") {
      hdmi = "HDR10-GAMMA_ST2084";
    } else if (signal == "hlg") {
      hdmi = "HDR10-GAMMA_HLG";
    }
  }
  kernel_write("/sys/class/amhdmitx/amhdmitx0/hdmi_hdr_status", hdmi);
}

void video_stopped()
{
  if (!hw::fake())
    return;
  {
    std::lock_guard<std::mutex> l(card().m);
    FakeCard &c = seeded();
    if (c.video_on)
      c.video_off_at = mono_us();
    c.video_on = false;
  }
  kernel_write("/sys/class/amhdmitx/amhdmitx0/hdmi_hdr_status", "SDR");
}

}  // namespace fake_kms

}  // namespace maml
