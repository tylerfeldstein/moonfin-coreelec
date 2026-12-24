// SPDX-License-Identifier: GPL-2.0-or-later
//
// Mixer: the snd_ctl implementation (from an earlier test program, proven on the
// box) and the fake card.
#include "mixer.h"

#include <alsa/asoundlib.h>

#include <cstdlib>
#include <map>
#include <mutex>

#include "hw.h"
#include "json.h"
#include "log.h"

namespace maml {
namespace audio {

static const char *TAG = "audio";

// ---------------------------------------------------------------- common

void Mixer::save_once(const std::string &control)
{
  for (const Saved &s : saved_)
    if (s.control == control)
      return;
  std::vector<long> v;
  if (read(control, &v))
    saved_.push_back({control, v});
}

bool Mixer::set_enum_index(const std::string &control, long index)
{
  std::vector<std::string> names;
  if (!items(control, &names)) {
    MAML_LOGW(TAG, "mixer: control '%s' not found", control.c_str());
    return false;
  }
  if (index < 0 || index >= static_cast<long>(names.size())) {
    MAML_LOGW(TAG, "mixer: '%s' has no item %ld", control.c_str(), index);
    return false;
  }
  std::vector<long> old;
  read(control, &old);
  save_once(control);
  bool ok = write(control, {index});
  std::vector<long> now;
  read(control, &now);
  bool held = ok && !now.empty() && now[0] == index;
  MAML_LOGI(TAG, "mixer: '%s' = %ld '%s' (was %ld '%s')%s", control.c_str(), index, names[index].c_str(),
            old.empty() ? -1 : old[0],
            !old.empty() && old[0] >= 0 && old[0] < static_cast<long>(names.size()) ? names[old[0]].c_str() : "?",
            held ? "" : " FAILED");
  return held;
}

bool Mixer::set_enum(const std::string &control, const std::string &item)
{
  std::vector<std::string> names;
  if (!items(control, &names)) {
    MAML_LOGW(TAG, "mixer: control '%s' not found", control.c_str());
    return false;
  }
  for (size_t i = 0; i < names.size(); i++)
    if (names[i] == item)
      return set_enum_index(control, static_cast<long>(i));
  MAML_LOGW(TAG, "mixer: '%s' has no item '%s'", control.c_str(), item.c_str());
  return false;
}

bool Mixer::get_enum(const std::string &control, long *index, std::string *item)
{
  std::vector<std::string> names;
  std::vector<long> v;
  if (!items(control, &names) || !read(control, &v) || v.empty())
    return false;
  if (index)
    *index = v[0];
  if (item)
    *item = v[0] >= 0 && v[0] < static_cast<long>(names.size()) ? names[v[0]] : "";
  return true;
}

bool Mixer::get_ints(const std::string &control, std::vector<long> *values)
{
  return read(control, values);
}

bool Mixer::set_ints(const std::string &control, const std::vector<long> &values)
{
  save_once(control);
  bool ok = write(control, values);
  std::vector<long> now;
  read(control, &now);
  ok = ok && now == values;
  std::string s;
  for (long v : now)
    s += (s.empty() ? "" : ",") + std::to_string(v);
  MAML_LOGI(TAG, "mixer: '%s' = %s%s", control.c_str(), s.c_str(), ok ? "" : " FAILED");
  return ok;
}

int Mixer::restore()
{
  int failed = 0;
  for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) {
    if (!write(it->control, it->values))
      failed++;
  }
  if (!saved_.empty())
    MAML_LOGI(TAG, "mixer: %zu control(s) put back, %d failed", saved_.size(), failed);
  saved_.clear();
  return failed;
}

// ---------------------------------------------------------------- ALSA

namespace {

class AlsaMixer final : public Mixer {
 public:
  ~AlsaMixer() override { close(); }

  bool open(const std::string &card) override
  {
    int r = snd_ctl_open(&ctl_, card.c_str(), 0);
    if (r < 0) {
      MAML_LOGW(TAG, "mixer: open %s: %s", card.c_str(), snd_strerror(r));
      ctl_ = nullptr;
      return false;
    }
    return true;
  }

  void close() override
  {
    if (ctl_)
      snd_ctl_close(ctl_);
    ctl_ = nullptr;
  }

 protected:
  bool lookup(const std::string &name, snd_ctl_elem_info_t *info, snd_ctl_elem_id_t *id)
  {
    if (!ctl_)
      return false;
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name.c_str());
    snd_ctl_elem_info_set_id(info, id);
    if (snd_ctl_elem_info(ctl_, info) < 0)
      return false;
    snd_ctl_elem_info_get_id(info, id);
    return true;
  }

  bool items(const std::string &control, std::vector<std::string> *names) override
  {
    snd_ctl_elem_info_t *info;
    snd_ctl_elem_id_t *id;
    snd_ctl_elem_info_alloca(&info);
    snd_ctl_elem_id_alloca(&id);
    if (!lookup(control, info, id) || snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_ENUMERATED)
      return false;
    names->clear();
    unsigned n = snd_ctl_elem_info_get_items(info);
    for (unsigned i = 0; i < n; i++) {
      snd_ctl_elem_info_set_item(info, i);
      snd_ctl_elem_info(ctl_, info);
      names->push_back(snd_ctl_elem_info_get_item_name(info));
    }
    return true;
  }

  bool read(const std::string &control, std::vector<long> *values) override
  {
    snd_ctl_elem_info_t *info;
    snd_ctl_elem_id_t *id;
    snd_ctl_elem_value_t *val;
    snd_ctl_elem_info_alloca(&info);
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    if (!lookup(control, info, id))
      return false;
    snd_ctl_elem_value_set_id(val, id);
    if (snd_ctl_elem_read(ctl_, val) < 0)
      return false;
    unsigned count = snd_ctl_elem_info_get_count(info);
    values->clear();
    switch (snd_ctl_elem_info_get_type(info)) {
    case SND_CTL_ELEM_TYPE_ENUMERATED:
      for (unsigned i = 0; i < count; i++)
        values->push_back(snd_ctl_elem_value_get_enumerated(val, i));
      return true;
    case SND_CTL_ELEM_TYPE_INTEGER:
    case SND_CTL_ELEM_TYPE_BOOLEAN:
      for (unsigned i = 0; i < count; i++)
        values->push_back(snd_ctl_elem_value_get_integer(val, i));
      return true;
    default:
      return false;
    }
  }

  bool write(const std::string &control, const std::vector<long> &values) override
  {
    snd_ctl_elem_info_t *info;
    snd_ctl_elem_id_t *id;
    snd_ctl_elem_value_t *val;
    snd_ctl_elem_info_alloca(&info);
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_value_alloca(&val);
    if (!lookup(control, info, id))
      return false;
    snd_ctl_elem_value_set_id(val, id);
    snd_ctl_elem_read(ctl_, val);
    unsigned count = snd_ctl_elem_info_get_count(info);
    snd_ctl_elem_type_t type = snd_ctl_elem_info_get_type(info);
    for (unsigned i = 0; i < count && i < values.size(); i++) {
      if (type == SND_CTL_ELEM_TYPE_ENUMERATED)
        snd_ctl_elem_value_set_enumerated(val, i, static_cast<unsigned>(values[i]));
      else
        snd_ctl_elem_value_set_integer(val, i, values[i]);
    }
    int r = snd_ctl_elem_write(ctl_, val);
    if (r < 0)
      MAML_LOGW(TAG, "mixer: write '%s': %s", control.c_str(), snd_strerror(r));
    return r >= 0;
  }

 private:
  snd_ctl_t *ctl_ = nullptr;
};

// ---------------------------------------------------------------- fake card

struct FakeCtl {
  std::vector<std::string> items;  // empty: integer control
  std::vector<long> values;
};

std::mutex g_fake_m;
std::map<std::string, FakeCtl> g_fake;
bool g_fake_seeded = false;

// Every fake control's values as the player left them (hw.h final dump).
std::string fake_final_fields()
{
  std::lock_guard<std::mutex> l(g_fake_m);
  JsonObject controls;
  for (const auto &kv : g_fake) {
    JsonArray a;
    for (long v : kv.second.values)
      a.add_raw(std::to_string(v));
    controls.add_raw(kv.first.c_str(), a.str());
  }
  JsonObject o;
  o.add_raw("controls", controls.str());
  std::string s = o.str();
  return s.substr(1, s.size() - 2);
}

void seed_fake_locked()
{
  // Values the idle box showed, and the item lists of its mixer.
  const std::vector<std::string> fmt = {"Stereo PCM",       "DTS RAW Mode", "Dolby Digital",       "DTS",
                                        "Dolby Digital Plus", "DTS-HD",     "Multi-channel LPCM", "Dolby TrueHD",
                                        "DTS-HD MA",        "HIGH SR Stereo LPCM", "Dolby Digital(Layout B)",
                                        "One Bit Audio"};
  g_fake.clear();
  g_fake["HDMITX Audio Source Select"] = {{"Spdif", "Spdif_b", "Tdm_A", "Tdm_B", "Tdm_C"}, {1}};
  g_fake["Audio spdif_b format"] = {fmt, {0}};
  g_fake["Audio I2S to HDMITX Format"] = {fmt, {0}};
  g_fake["Audio spdif format"] = {fmt, {0}};
  g_fake["spdif_b out channel status"] = {{}, {0}};
  g_fake["spdif out channel status"] = {{}, {0x02000100}};
  g_fake["PCM Playback Volume"] = {{}, {255, 255}};
  std::vector<long> lpcm = {255, 255};
  if (const char *e = getenv("MAML_FAKE_LPCM_VOLUME")) {
    long a = 255, b = 255;
    if (sscanf(e, "%ld,%ld", &a, &b) >= 1)
      lpcm = {a, b};
  }
  g_fake["LPCM Playback Volume"] = {{}, lpcm};
  g_fake_seeded = true;
  hw::fake_add_final_dump("mixer", fake_final_fields);
}

class FakeMixer final : public Mixer {
 public:
  bool open(const std::string &card) override
  {
    std::lock_guard<std::mutex> l(g_fake_m);
    if (!g_fake_seeded)
      seed_fake_locked();
    card_ = card;
    return true;
  }
  void close() override {}

 protected:
  bool items(const std::string &control, std::vector<std::string> *names) override
  {
    std::lock_guard<std::mutex> l(g_fake_m);
    auto it = g_fake.find(control);
    if (it == g_fake.end() || it->second.items.empty())
      return false;
    *names = it->second.items;
    return true;
  }

  bool read(const std::string &control, std::vector<long> *values) override
  {
    std::lock_guard<std::mutex> l(g_fake_m);
    auto it = g_fake.find(control);
    if (it == g_fake.end())
      return false;
    *values = it->second.values;
    return true;
  }

  bool write(const std::string &control, const std::vector<long> &values) override
  {
    std::lock_guard<std::mutex> l(g_fake_m);
    auto it = g_fake.find(control);
    if (it == g_fake.end())
      return false;
    it->second.values = values;
    JsonObject o;
    o.add("card", card_).add("control", control);
    JsonArray a;
    for (long v : values)
      a.add_raw(std::to_string(v));
    o.add_raw("values", a.str());
    if (!it->second.items.empty() && !values.empty() && values[0] >= 0 &&
        values[0] < static_cast<long>(it->second.items.size()))
      o.add("item", it->second.items[values[0]]);
    std::string s = o.str();
    hw::fake_record("mixer", s.substr(1, s.size() - 2));
    return true;
  }

 private:
  std::string card_;
};

}  // namespace

std::unique_ptr<Mixer> create_alsa_mixer()
{
  return std::make_unique<AlsaMixer>();
}

std::unique_ptr<Mixer> create_fake_mixer()
{
  return std::make_unique<FakeMixer>();
}

std::vector<long> fake_mixer_values(const std::string &control)
{
  std::lock_guard<std::mutex> l(g_fake_m);
  if (!g_fake_seeded)
    seed_fake_locked();
  auto it = g_fake.find(control);
  return it == g_fake.end() ? std::vector<long>{} : it->second.values;
}

void fake_mixer_reset()
{
  std::lock_guard<std::mutex> l(g_fake_m);
  seed_fake_locked();
}

}  // namespace audio
}  // namespace maml
