// SPDX-License-Identifier: GPL-2.0-or-later
//
// Hardware access shared by every module: sysfs through one configurable
// root, the switch to the fake hardware layer, and the record the fakes
// write. Owned by the core; modules use it and never change it.
//
// Environment:
//   MAML_FAKE_HW=1     Use the fake hardware layer. Each module that talks to
//                      hardware (libamcodec, /dev/video10, DRM, ALSA) checks
//                      hw::fake() and routes to its own fake, which lives in
//                      its own directory (src/video/fake_*, src/audio/fake_*,
//                      ...). The core does not know the fakes.
//   MAML_SYSFS_ROOT    Prefix for every /sys path (default "/"). With
//                      MAML_FAKE_HW=1 and no MAML_SYSFS_ROOT, the player
//                      uses a fresh tree $TMPDIR/maml-fake-sysfs-<pid> (or
//                      under /tmp). With MAML_FAKE_HW=1 the tree, given or
//                      fresh, is created at the first use and every file of
//                      fake_seed_defaults that is missing is written with
//                      the idle value the box showed in measurements on the box. Nothing is
//                      removed at exit (the test reads the tree afterwards).
//   MAML_FAKE_HW_LOG   File the fakes append their record to, one JSON object
//                      per line (codec_init parameters, DRM property writes,
//                      modesets, QBUF/DQBUF, ALSA hw_params, ...). Default:
//                      no file; the records go to the log at debug level.
//
// Rules for modules:
//   - Every sysfs access goes through read_text/read_int/write_text (or
//     sys_path for code that needs the path itself, such as open() for
//     poll). Never a literal "/sys/..." passed to fopen/open directly.
//   - Every value a module changes is saved first and put back on close;
//     SysfsSaver does the bookkeeping.
//   - DRM: with MAML_FAKE_HW=1 the fd the player gets may be a placeholder
//     (amlplay passes one; see drm_fd_is_placeholder). A module never issues
//     a DRM ioctl on it: its fake DRM layer records the writes instead.
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace maml {
namespace hw {

// True when MAML_FAKE_HW=1 (read once).
bool fake();

// The sysfs root, always ending in '/'. "/" on the box.
const std::string &sysfs_root();

// Maps an absolute path ("/sys/class/video/axis") under the root. Paths not
// starting with "/sys/" are returned unchanged.
std::string sys_path(const std::string &abs_path);

// Reads a sysfs file; the trailing newline and spaces are removed. False
// when it cannot be read.
bool read_text(const std::string &abs_path, std::string *out);
// The first integer in the file (decimal, or hex with 0x).
bool read_int(const std::string &abs_path, int64_t *out);

// Writes value with a single write() and no newline added (the attributes
// the player uses accept that, as Kodi's SysfsUtils writes them). Returns 0
// or MAML_ERR_DEVICE. Logged at debug level; recorded under fake().
int write_text(const std::string &abs_path, const std::string &value);

// Remembers the first value of every path written through it and puts them
// back in reverse order. Not thread-safe; one per module instance.
class SysfsSaver {
 public:
  // Saves the current value (once per path) and writes the new one.
  int write(const std::string &abs_path, const std::string &value);
  // Saves the current value without writing (for values changed elsewhere,
  // for example by the decoder driver).
  void save(const std::string &abs_path);
  // Writes every saved value back, last saved first, and forgets them.
  // Returns the number of writes that failed.
  int restore_all();
  const std::vector<std::pair<std::string, std::string>> &saved() const { return saved_; }

 private:
  std::vector<std::pair<std::string, std::string>> saved_;
};

// ---- fake layer support

// Creates the file under the fake root with value when it does not exist
// (parents included). Used by fake_seed_defaults and by a module's fake to
// add the files it needs. No-op unless fake() is true.
void fake_seed(const std::string &abs_path, const std::string &value);
// The idle values of the box, as measured (sysfs, DRM properties and
// samples.txt before play): display mode 2160p60hz, tsync 1, freerun 1,
// disable_video 1, axis, screen_mode, vfm map, Dolby Vision status idle,
// HDMI SDR. The core runs it at the first use of the fake root; running it
// again changes nothing (existing files are kept).
void fake_seed_defaults();

// Appends one record to MAML_FAKE_HW_LOG: {"t_us":..., "component":"...",
// <fields>}. fields is the inside of a JSON object (`"a":1,"b":"x"`), built
// with JsonObject and stripped of its braces, or empty. Thread-safe.
void fake_record(const char *component, const std::string &fields);

// Registers a function that describes a fake's current state as JSON fields
// (the inside of an object, as fake_record takes them). fake_dump_final()
// records each registered function once, under its component with
// "op":"final", in registration order. maml_destroy calls it under fake(),
// so a test reads the state the player left behind (the restore check of
// test/e2e). Registering the same function twice keeps one entry.
void fake_add_final_dump(const char *component, std::string (*fields)());
void fake_dump_final();

// True when fake() and fd is the placeholder amlplay passes in place of a
// DRM master fd (a memfd named "maml-fake-drm"). The shell never passes one.
bool drm_fd_is_placeholder(int fd);

}  // namespace hw
}  // namespace maml
