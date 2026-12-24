// SPDX-License-Identifier: GPL-2.0-or-later
//
// ALSA mixer controls of card AMLAUGESOUND: the HDMITX routing written
// before every PCM open, and LPCM Playback Volume. Every value written is
// saved first and put back by restore(), last first (an earlier test program).
//
// Two implementations: the real one (snd_ctl on hw:0) and, under
// MAML_FAKE_HW=1, a fake card in this process that starts with the values
// the box showed when idle and records every write with hw::fake_record
// ("mixer"). MAML_FAKE_LPCM_VOLUME="a,b" seeds the fake's LPCM Playback
// Volume (default 255,255, as measured).
#pragma once

#include <memory>
#include <string>
#include <vector>

namespace maml {
namespace audio {

class Mixer {
 public:
  virtual ~Mixer() = default;

  virtual bool open(const std::string &card) = 0;
  virtual void close() = 0;

  // Enumerated control by item name or index. Saves the old value once.
  bool set_enum(const std::string &control, const std::string &item);
  bool set_enum_index(const std::string &control, long index);
  bool get_enum(const std::string &control, long *index, std::string *item);
  // Integer control, every value.
  bool get_ints(const std::string &control, std::vector<long> *values);
  bool set_ints(const std::string &control, const std::vector<long> &values);
  // Writes back every saved value, last saved first. Returns the failures.
  int restore();

 protected:
  // Primitives of an implementation.
  virtual bool items(const std::string &control, std::vector<std::string> *names) = 0;  // false: not enumerated or absent
  virtual bool read(const std::string &control, std::vector<long> *values) = 0;
  virtual bool write(const std::string &control, const std::vector<long> &values) = 0;

 private:
  struct Saved {
    std::string control;
    std::vector<long> values;
  };
  void save_once(const std::string &control);
  std::vector<Saved> saved_;
};

std::unique_ptr<Mixer> create_alsa_mixer();
std::unique_ptr<Mixer> create_fake_mixer();

// For tests: the fake card's current values of a control (empty if absent).
std::vector<long> fake_mixer_values(const std::string &control);
// For tests: puts the fake card back to its seed values.
void fake_mixer_reset();

}  // namespace audio
}  // namespace maml
