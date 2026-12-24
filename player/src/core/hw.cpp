// SPDX-License-Identifier: GPL-2.0-or-later
#include "hw.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "common.h"
#include "json.h"
#include "log.h"

namespace maml {
namespace hw {

static const char *TAG = "hw";

static bool env_true(const char *name)
{
  const char *v = getenv(name);
  return v && (!strcmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "yes"));
}

bool fake()
{
  static const bool f = env_true("MAML_FAKE_HW");
  return f;
}

static bool mkdirs(const std::string &dir)
{
  if (dir.empty())
    return true;
  struct stat st;
  if (stat(dir.c_str(), &st) == 0)
    return S_ISDIR(st.st_mode);
  size_t slash = dir.rfind('/');
  if (slash != std::string::npos && slash > 0 && !mkdirs(dir.substr(0, slash)))
    return false;
  return mkdir(dir.c_str(), 0755) == 0 || errno == EEXIST;
}

static std::string make_root()
{
  const char *env = getenv("MAML_SYSFS_ROOT");
  std::string root = env && *env ? env : "";
  bool created = false;
  if (root.empty()) {
    if (!fake())
      return "/";
    const char *tmp = getenv("TMPDIR");
    root = std::string(tmp && *tmp ? tmp : "/tmp") + "/maml-fake-sysfs-" + std::to_string(getpid());
    created = true;
  }
  if (root.back() != '/')
    root += '/';
  if (fake() && !mkdirs(root.substr(0, root.size() - 1)))
    MAML_LOGE(TAG, "cannot create the fake sysfs root %s", root.c_str());
  if (root != "/")
    MAML_LOGI(TAG, "sysfs root %s%s", root.c_str(), created ? " (fake, created)" : "");
  return root;
}

static std::string join_root(const std::string &root, const std::string &abs_path)
{
  if (abs_path.compare(0, 5, "/sys/") != 0 || root == "/")
    return abs_path;
  return root + abs_path.substr(1);
}

static void seed_at(const std::string &root, const std::string &abs_path, const std::string &value);
static void seed_defaults_at(const std::string &root);

const std::string &sysfs_root()
{
  // Seeding happens inside the one-time initialisation and uses the root
  // directly (not sys_path, which would come back here).
  static const std::string root = [] {
    std::string r = make_root();
    if (fake())
      seed_defaults_at(r);
    return r;
  }();
  return root;
}

std::string sys_path(const std::string &abs_path)
{
  return join_root(sysfs_root(), abs_path);
}

bool read_text(const std::string &abs_path, std::string *out)
{
  std::string p = sys_path(abs_path);
  int fd = open(p.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return false;
  std::string s;
  char buf[4096];
  for (;;) {
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      break;
    s.append(buf, static_cast<size_t>(n));
    if (s.size() > (1 << 20))
      break;
  }
  close(fd);
  while (!s.empty() && (s.back() == '\n' || s.back() == ' ' || s.back() == '\r' || s.back() == '\t'))
    s.pop_back();
  *out = std::move(s);
  return true;
}

bool read_int(const std::string &abs_path, int64_t *out)
{
  std::string s;
  if (!read_text(abs_path, &s))
    return false;
  const char *p = s.c_str();
  while (*p && !(*p == '-' || (*p >= '0' && *p <= '9')))
    p++;
  if (!*p)
    return false;
  char *end = nullptr;
  long long v = strtoll(p, &end, 0);
  if (end == p)
    return false;
  *out = v;
  return true;
}

int write_text(const std::string &abs_path, const std::string &value)
{
  std::string p = sys_path(abs_path);
  // Under the fake layer the record carries the value found before the
  // write, so a test can tell whether everything was put back.
  std::string before;
  bool had_before = fake() && read_text(abs_path, &before);
  // The fake tree is a plain directory: truncate so a shorter value does
  // not leave the tail of the old one. Real sysfs attributes ignore O_TRUNC.
  int flags = O_WRONLY | O_CLOEXEC | (fake() ? O_CREAT | O_TRUNC : 0);
  int fd = open(p.c_str(), flags, 0644);
  int err = 0;
  if (fd < 0) {
    err = errno;
  } else {
    ssize_t n;
    do {
      n = write(fd, value.data(), value.size());
    } while (n < 0 && errno == EINTR);
    if (n != static_cast<ssize_t>(value.size()))
      err = n < 0 ? errno : EIO;
    close(fd);
  }
  if (err)
    MAML_LOGW(TAG, "write %s = \"%s\" failed: %s", abs_path.c_str(), value.c_str(), strerror(err));
  else
    MAML_LOGD(TAG, "write %s = \"%s\"", abs_path.c_str(), value.c_str());
  if (fake()) {
    JsonObject o;
    o.add("op", "write").add("path", abs_path).add("value", value).add("ok", err == 0);
    if (had_before)
      o.add("old", before);
    std::string j = o.str();
    fake_record("sysfs", j.substr(1, j.size() - 2));
  }
  return err ? MAML_ERR_DEVICE : MAML_OK;
}

// ---- SysfsSaver

void SysfsSaver::save(const std::string &abs_path)
{
  for (const auto &kv : saved_)
    if (kv.first == abs_path)
      return;
  std::string v;
  if (!read_text(abs_path, &v)) {
    MAML_LOGW(TAG, "cannot read %s to save it", abs_path.c_str());
    return;
  }
  saved_.emplace_back(abs_path, v);
}

int SysfsSaver::write(const std::string &abs_path, const std::string &value)
{
  save(abs_path);
  return write_text(abs_path, value);
}

int SysfsSaver::restore_all()
{
  int failed = 0;
  for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) {
    // Some files read back as "1:full stretch" or "1: enabled" but take the
    // number alone (screen_mode answers EINVAL to the whole text).
    std::string v = it->second;
    size_t digits = v.find_first_not_of("0123456789");
    if (digits != std::string::npos && digits > 0 && v[digits] == ':')
      v.resize(digits);
    if (write_text(it->first, v) != MAML_OK)
      failed++;
  }
  saved_.clear();
  return failed;
}

// ---- fake layer

void fake_seed(const std::string &abs_path, const std::string &value)
{
  if (!fake())
    return;
  seed_at(sysfs_root(), abs_path, value);
}

static void seed_at(const std::string &root, const std::string &abs_path, const std::string &value)
{
  std::string p = join_root(root, abs_path);
  struct stat st;
  if (stat(p.c_str(), &st) == 0)
    return;
  size_t slash = p.rfind('/');
  if (slash != std::string::npos)
    mkdirs(p.substr(0, slash));
  FILE *f = fopen(p.c_str(), "w");
  if (!f) {
    MAML_LOGW(TAG, "cannot seed %s", p.c_str());
    return;
  }
  fputs(value.c_str(), f);
  fputc('\n', f);
  fclose(f);
}

void fake_seed_defaults()
{
  if (fake())
    seed_defaults_at(sysfs_root());
}

static void seed_defaults_at(const std::string &root)
{
  // Idle values of the AM9 Pro with Kodi running
  // (read from its sysfs and DRM properties).
  static const char *const kSeeds[][2] = {
      {"/sys/class/display/mode", "2160p60hz"},
      {"/sys/class/tsync/enable", "1"},
      {"/sys/class/video/freerun_mode", "1"},
      {"/sys/class/video/disable_video", "1"},
      {"/sys/class/video/axis", "0 278 3839 1881"},
      {"/sys/class/video/screen_mode", "1"},
      {"/sys/module/amvdec_h265/parameters/nal_skip_policy", "2"},
      {"/sys/module/amvdec_h265/parameters/pre_decode_buf_level", "4096"},
      // /sys/class/vfm/map
      {"/sys/class/vfm/map",
       "[00]  default { decoder(0) amvideo}\n[01]  default_amlvideo2 { vdin1(0) amlvideo2.1}\n"
       "[02]  dvblpath { dvbldec(0) amlvideo(0) deinterlace(0) amvideo}\n[03]  dvelpath { dveldec(0) dvel}\n"
       "[04]  dvblpath2 { dvbldec2(0) videopip}\n[05]  dvelpath2 { dveldec2(0) dvel}\n"
       "[06]  dvhdmiin { dv_vdin(0) amvideo}"},
      {"/sys/class/vdec/vdec_status", "No vdec."},
      {"/sys/class/amhdmitx/amhdmitx0/hpd_state", "1"},
      {"/sys/class/amhdmitx/amhdmitx0/hdmi_hdr_status", "SDR"},
      {"/sys/class/amhdmitx/amhdmitx0/config",
       "VIC: 97 3840x2160p60hz\nColour depth: 10-bit\nColourspace: YUV422\nColour range: limited\nEOTF: SDR\n"
       "Colourimetry: BT.709"},
      {"/sys/module/aml_media/parameters/amdv_graphic_max", "0"},
      {"/sys/class/amdolby_vision/force_priority", "0"},
      {"/sys/class/amdolby_vision/src_format", "vd1(inst0): NONE FORMAT_SDR\ngraphic: FORMAT_SDR"},
      {"/sys/class/amdolby_vision/dv_video_on", "0"},
      {"/sys/class/amdolby_vision/dv_core1_detunnel", "1"},
      {"/sys/class/amdolby_vision/dv_inst_status",
       "enable multi core1: 0\nvalid num 0, pri_input: 0\nvd1_inst_id 0, vd2_inst_id: 0\ndv inst status:\n"
       "[inst1]:mapped 0,valid 0,vd4,fmt NONE,0x0\n[inst2]:mapped 0,valid 0,vd4,fmt NONE,0x0\n"
       "[inst3]:mapped 0,valid 0,vd4,fmt NONE,0x0\n[inst4]:mapped 0,valid 0,vd4,fmt NONE,0x0"},
  };
  for (const auto &s : kSeeds)
    seed_at(root, s[0], s[1]);
}

static std::mutex g_record_m;

void fake_record(const char *component, const std::string &fields)
{
  std::string line = "{\"t_us\":" + std::to_string(mono_us()) + ",\"component\":" + json_quote(component ? component : "") +
                     (fields.empty() ? "" : "," + fields) + "}\n";
  static const char *path = getenv("MAML_FAKE_HW_LOG");
  if (!path || !*path) {
    MAML_LOGD("fake", "%s", line.substr(0, line.size() - 1).c_str());
    return;
  }
  std::lock_guard<std::mutex> l(g_record_m);
  FILE *f = fopen(path, "a");
  if (!f)
    return;
  fputs(line.c_str(), f);
  fclose(f);
}

namespace {
struct FinalDump {
  const char *component;
  std::string (*fields)();
};
std::mutex g_final_m;
std::vector<FinalDump> &final_dumps()
{
  static std::vector<FinalDump> v;
  return v;
}
}  // namespace

void fake_add_final_dump(const char *component, std::string (*fields)())
{
  std::lock_guard<std::mutex> l(g_final_m);
  for (const FinalDump &d : final_dumps())
    if (d.fields == fields)
      return;
  final_dumps().push_back({component, fields});
}

void fake_dump_final()
{
  if (!fake())
    return;
  std::vector<FinalDump> dumps;
  {
    std::lock_guard<std::mutex> l(g_final_m);
    dumps = final_dumps();
  }
  for (const FinalDump &d : dumps) {
    std::string f = d.fields();
    fake_record(d.component, "\"op\":\"final\"" + (f.empty() ? "" : "," + f));
  }
}

bool drm_fd_is_placeholder(int fd)
{
  if (!fake() || fd < 0)
    return false;
  char link[64], target[256] = {0};
  snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
  ssize_t n = readlink(link, target, sizeof(target) - 1);
  return n > 0 && strstr(target, "maml-fake-drm") != nullptr;
}

}  // namespace hw
}  // namespace maml
