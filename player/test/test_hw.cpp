// SPDX-License-Identifier: GPL-2.0-or-later
//
// The hardware access layer (src/internal/hw.h) under MAML_FAKE_HW=1: the
// sysfs root, the seeded idle values, writes and SysfsSaver's restore, and
// the fake record. ctest runs it with MAML_FAKE_HW=1, MAML_SYSFS_ROOT and
// MAML_FAKE_HW_LOG pointing into the build tree; it removes both first.
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <sstream>

#include "check.h"
#include "hw.h"
#include "moonfin_aml.h"
#include "json.h"

using namespace maml;

static std::string slurp(const std::string &path)
{
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

TEST(hw_fake_root_and_seeds)
{
  CHECK(hw::fake());
  const char *root_env = getenv("MAML_SYSFS_ROOT");
  CHECK(root_env != nullptr);
  std::string root = hw::sysfs_root();
  CHECK_EQ(root, std::string(root_env ? root_env : "") + "/");
  CHECK_EQ(hw::sys_path("/sys/class/video/axis"), root + "sys/class/video/axis");
  CHECK_EQ(hw::sys_path("/dev/video10"), std::string("/dev/video10"));

  std::string v;
  CHECK(hw::read_text("/sys/class/display/mode", &v));
  CHECK_EQ(v, std::string("2160p60hz"));
  int64_t n = -1;
  CHECK(hw::read_int("/sys/class/tsync/enable", &n));
  CHECK_EQ(n, static_cast<int64_t>(1));
  CHECK(hw::read_text("/sys/class/vfm/map", &v));
  CHECK(v.find("dvelpath { dveldec(0) dvel}") != std::string::npos);
  CHECK(!hw::read_text("/sys/class/does/not/exist", &v));
}

TEST(hw_saver_restores_in_reverse)
{
  hw::SysfsSaver named;  // the box reads "1:full stretch" and takes only the number
  CHECK_EQ(hw::write_text("/sys/class/video/screen_mode", "1:full stretch"), MAML_OK);
  CHECK_EQ(named.write("/sys/class/video/screen_mode", "0"), MAML_OK);
  CHECK_EQ(named.restore_all(), 0);
  std::string mode;
  CHECK(hw::read_text("/sys/class/video/screen_mode", &mode));
  CHECK_EQ(mode, std::string("1"));
  hw::SysfsSaver s;
  CHECK_EQ(s.write("/sys/class/tsync/enable", "0"), MAML_OK);
  CHECK_EQ(s.write("/sys/class/video/freerun_mode", "1"), MAML_OK);
  CHECK_EQ(s.write("/sys/class/video/axis", "0 0 3839 2159"), MAML_OK);
  CHECK_EQ(s.write("/sys/class/video/axis", "10 10 100 100"), MAML_OK);  // saved once
  std::string v;
  CHECK(hw::read_text("/sys/class/video/axis", &v));
  CHECK_EQ(v, std::string("10 10 100 100"));
  CHECK_EQ(s.saved().size(), static_cast<size_t>(3));
  CHECK_EQ(s.restore_all(), 0);
  CHECK(hw::read_text("/sys/class/video/axis", &v));
  CHECK_EQ(v, std::string("0 278 3839 1881"));
  CHECK(hw::read_text("/sys/class/tsync/enable", &v));
  CHECK_EQ(v, std::string("1"));
  CHECK(s.saved().empty());
}

TEST(hw_seed_does_not_overwrite)
{
  hw::fake_seed("/sys/class/display/mode", "1080p24hz");
  std::string v;
  CHECK(hw::read_text("/sys/class/display/mode", &v));
  CHECK_EQ(v, std::string("2160p60hz"));
  hw::fake_seed("/sys/class/test_only/new/attr", "42");
  int64_t n = 0;
  CHECK(hw::read_int("/sys/class/test_only/new/attr", &n));
  CHECK_EQ(n, static_cast<int64_t>(42));
}

TEST(hw_record_log)
{
  const char *log = getenv("MAML_FAKE_HW_LOG");
  CHECK(log != nullptr);
  hw::fake_record("unit", "\"op\":\"probe\",\"value\":7");
  std::string all = slurp(log ? log : "");
  // Every line is one JSON object; the sysfs writes above are recorded too.
  std::istringstream is(all);
  std::string line;
  int lines = 0, writes = 0, probes = 0;
  while (std::getline(is, line)) {
    JsonValue v;
    CHECK(json_parse(line, v));
    CHECK(v.get_int("t_us", 0) > 0);
    lines++;
    if (v.get_string("component", "") == "sysfs" && v.get_string("op", "") == "write")
      writes++;
    if (v.get_string("component", "") == "unit" && v.get_int("value", 0) == 7)
      probes++;
  }
  CHECK(writes >= 7);
  CHECK_EQ(probes, 1);
  CHECK(lines >= 8);
}

TEST(hw_placeholder_fd)
{
  CHECK(!hw::drm_fd_is_placeholder(-1));
  CHECK(!hw::drm_fd_is_placeholder(0));
}

CHECK_MAIN()
