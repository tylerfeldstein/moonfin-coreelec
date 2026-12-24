// SPDX-License-Identifier: GPL-2.0-or-later
//
// The C API end to end on the generated sample, with the test fakes for the
// video, audio, sync, subtitle and display modules: event order, position
// rate, pause, seek, track switches, end of file, stop, state JSON.
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "common.h"
#include "json.h"
#include "moonfin_aml.h"
#include "sample_mkv.h"

using namespace maml;

namespace {

struct Recorder {
  std::mutex m;
  std::condition_variable cv;
  std::vector<std::string> raw;
  std::vector<JsonValue> events;
  int64_t t0 = 0;
  std::vector<int64_t> position_times;  // mono us of each position event while playing

  static void cb(void *user, const char *json)
  {
    auto *r = static_cast<Recorder *>(user);
    JsonValue v;
    json_parse(json, v);
    // A bitmap event hands over a buffer; this test frees it.
    if (v.get_string("type", "") == "subtitle_bitmap" && v.get_int("buffer", 0))
      maml_free(reinterpret_cast<void *>(static_cast<uintptr_t>(v.get_int("buffer", 0))));
    std::lock_guard<std::mutex> l(r->m);
    if (v.get_string("type", "") == "position")
      r->position_times.push_back(mono_us());
    r->raw.emplace_back(json);
    r->events.push_back(std::move(v));
    r->cv.notify_all();
  }

  // Waits for an event matching pred after index `from`; returns its index or -1.
  template <typename P>
  int wait_for(P pred, int timeout_ms, size_t from = 0)
  {
    std::unique_lock<std::mutex> l(m);
    int found = -1;
    cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] {
      for (size_t i = from; i < events.size(); i++)
        if (pred(events[i])) {
          found = static_cast<int>(i);
          return true;
        }
      return false;
    });
    return found;
  }

  int wait_state(const std::string &s, int timeout_ms, size_t from = 0)
  {
    return wait_for([&](const JsonValue &v) { return v.get_string("type", "") == "state" && v.get_string("state", "") == s; },
                    timeout_ms, from);
  }

  size_t size()
  {
    std::lock_guard<std::mutex> l(m);
    return events.size();
  }

  JsonValue at(int i)
  {
    std::lock_guard<std::mutex> l(m);
    return events[static_cast<size_t>(i)];
  }

  int first_of(const std::string &type)
  {
    std::lock_guard<std::mutex> l(m);
    for (size_t i = 0; i < events.size(); i++)
      if (events[i].get_string("type", "") == type)
        return static_cast<int>(i);
    return -1;
  }

  void dump()
  {
    std::lock_guard<std::mutex> l(m);
    for (const std::string &s : raw)
      fprintf(stderr, "  event %s\n", s.c_str());
  }
};

std::string sample_path()
{
  static std::string path = [] {
    std::string p = "/tmp/maml_test_player_" + std::to_string(getpid()) + ".mkv";
    sample::write(p);
    return p;
  }();
  return path;
}

int64_t last_position(Recorder &r)
{
  std::lock_guard<std::mutex> l(r.m);
  for (size_t i = r.events.size(); i-- > 0;)
    if (r.events[i].get_string("type", "") == "position")
      return r.events[i].get_int("ms", -1);
  return -1;
}

}  // namespace

TEST(player_open_play_to_end)
{
  Recorder r;
  maml_player *p = maml_create(-1, &Recorder::cb, &r);
  CHECK(p != nullptr);
  CHECK_EQ(maml_play(p), MAML_ERR_STATE);  // nothing open
  CHECK_EQ(maml_open(p, nullptr, nullptr, 0, nullptr), MAML_ERR_INVALID);
  CHECK_EQ(maml_open(p, sample_path().c_str(), nullptr, 0, "{\"audio\": "), MAML_ERR_INVALID);
  CHECK_EQ(maml_open(p, sample_path().c_str(), nullptr, 0, "{\"subtitle\": 3, \"preroll_ms\": 300}"), MAML_OK);

  int playing = r.wait_state("playing", 5000);
  CHECK(playing >= 0);
  // Order: opening, duration, tracks, video, buffering, ..., playing.
  int opening = r.wait_state("opening", 0);
  int duration = r.first_of("duration");
  int tracks = r.first_of("tracks");
  int video = r.first_of("video");
  int buffering = r.wait_state("buffering", 0);
  CHECK(opening == 0);
  CHECK(opening < duration && duration < tracks && tracks < video && video < buffering && buffering < playing);
  if (duration >= 0)
    CHECK_EQ(r.at(duration).get_int("ms", 0), sample::kDurationMs);
  if (video >= 0) {
    JsonValue v = r.at(video);
    CHECK_EQ(v.get_int("dv_profile", 0), static_cast<int64_t>(7));
    CHECK(v.get_bool("el_present", false));
    CHECK(v.get_bool("fel", false));
    CHECK_EQ(v.get_string("hdr_type", ""), std::string("dolby_vision"));
    CHECK_EQ(v.get_string("profile", ""), std::string("Main 10"));
  }
  if (tracks >= 0) {
    JsonValue t = r.at(tracks);
    const JsonValue *a = t.get("audio");
    const JsonValue *s = t.get("subtitle");
    CHECK(a && a->arr.size() == 2);
    CHECK(s && s->arr.size() == 2);
    const JsonValue *sel = t.get("selected");
    CHECK(sel && sel->get_int("audio", -9) == 1 && sel->get_int("subtitle", -9) == 3 && sel->get_int("video", -9) == 0);
  }

  // Subtitle cues arrive as text events.
  CHECK(r.wait_for([](const JsonValue &v) {
          return v.get_string("type", "") == "subtitle_text" && v.get_string("text", "").find("Cue 0") == 0;
        }, 3000) >= 0);

  // Plays to the end (10 s) with position events at least 4 per second.
  int ended = r.wait_state("ended", 15000);
  CHECK(ended >= 0);
  if (ended >= 0)
    CHECK_EQ(r.at(ended).get_string("reason", ""), std::string("eof"));
  {
    std::lock_guard<std::mutex> l(r.m);
    size_t n = r.position_times.size();
    CHECK(n >= 36);  // ~10 s at 4 per second
  }
  int64_t lp = last_position(r);
  CHECK(lp >= sample::kDurationMs - 200 && lp <= sample::kDurationMs);

  char *st = maml_get_state_json(p);
  CHECK(st != nullptr);
  JsonValue sv;
  CHECK(json_parse(st ? st : "", sv));
  CHECK_EQ(sv.get_string("state", ""), std::string("ended"));
  maml_free(st);

  size_t before = r.size();
  CHECK_EQ(maml_stop(p), MAML_OK);
  int stopped = r.wait_for([](const JsonValue &v) {
    return v.get_string("type", "") == "state" && v.get_string("reason", "") == "stopped";
  }, 2000, before);
  CHECK(stopped >= 0);
  maml_destroy(p);
  if (check::failures())
    r.dump();
}

TEST(player_pause_seek_switch)
{
  Recorder r;
  maml_player *p = maml_create(-1, &Recorder::cb, &r);
  CHECK_EQ(maml_open(p, sample_path().c_str(), "{\"X-Test\": \"1\"}", 2000, "{\"autoplay\": false}"), MAML_OK);
  int paused = r.wait_state("paused", 5000);
  CHECK(paused >= 0);
  CHECK(r.wait_state("playing", 0) < 0);
  int64_t pos = last_position(r);
  CHECK(pos >= 1900 && pos <= 2100);

  size_t mark = r.size();
  CHECK_EQ(maml_play(p), MAML_OK);
  CHECK(r.wait_state("playing", 3000, mark) >= 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(600));
  pos = last_position(r);
  CHECK(pos >= 2200 && pos <= 3200);

  mark = r.size();
  CHECK_EQ(maml_pause(p), MAML_OK);
  int paused_at = r.wait_state("paused", 2000, mark);
  CHECK(paused_at >= 0);
  // The position event the pause sends follows the state event.
  CHECK(r.wait_for([](const JsonValue &v) { return v.get_string("type", "") == "position"; }, 2000,
                   static_cast<size_t>(paused_at + 1)) >= 0);
  int64_t at_pause = last_position(r);
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  char *st = maml_get_state_json(p);
  JsonValue sv;
  json_parse(st ? st : "", sv);
  maml_free(st);
  CHECK(std::llabs(sv.get_int("position_ms", -1) - at_pause) < 100);

  // Seek while paused: buffering, then paused again at the target.
  mark = r.size();
  CHECK_EQ(maml_seek(p, 6000), MAML_OK);
  CHECK(r.wait_state("buffering", 2000, mark) >= 0);
  CHECK(r.wait_state("paused", 3000, mark) >= 0);
  pos = last_position(r);
  CHECK(pos >= 5900 && pos <= 6100);

  // Audio switch: tracks event with the new selection and a re-seek.
  mark = r.size();
  CHECK_EQ(maml_set_audio_track(p, 2), MAML_OK);
  CHECK(r.wait_for([](const JsonValue &v) {
          const JsonValue *sel = v.get("selected");
          return v.get_string("type", "") == "tracks" && sel && sel->get_int("audio", -1) == 2;
        }, 3000, mark) >= 0);
  CHECK(r.wait_state("paused", 3000, mark) >= 0);
  // Not an audio stream: recoverable error.
  mark = r.size();
  CHECK_EQ(maml_set_audio_track(p, 3), MAML_OK);
  CHECK(r.wait_for([](const JsonValue &v) {
          return v.get_string("type", "") == "error" && v.get_bool("recoverable", false);
        }, 2000, mark) >= 0);

  // Subtitles on, then off.
  mark = r.size();
  CHECK_EQ(maml_set_subtitle_track(p, 3), MAML_OK);
  CHECK(r.wait_for([](const JsonValue &v) {
          const JsonValue *sel = v.get("selected");
          return v.get_string("type", "") == "tracks" && sel && sel->get_int("subtitle", -1) == 3;
        }, 3000, mark) >= 0);
  CHECK_EQ(maml_play(p), MAML_OK);
  CHECK(r.wait_for([](const JsonValue &v) { return v.get_string("type", "") == "subtitle_text"; }, 4000, mark) >= 0);
  CHECK_EQ(maml_set_subtitle_track(p, -1), MAML_OK);

  CHECK_EQ(maml_set_video_rect(p, 100, 100, 960, 540), MAML_OK);
  CHECK_EQ(maml_set_audio_delay_ms(p, 120), MAML_OK);
  CHECK_EQ(maml_set_speed(p, 0), MAML_ERR_INVALID);
  std::this_thread::sleep_for(std::chrono::milliseconds(700));
  st = maml_get_state_json(p);
  json_parse(st ? st : "", sv);
  maml_free(st);
  CHECK_EQ(sv.get_int("audio_delay_ms", 0), static_cast<int64_t>(120));
  CHECK(sv.get("rect") && sv.get("rect")->arr.size() == 4);
  CHECK(sv.get("output") && sv.get("output")->get_string("decoder", "") == "stub");

  // An output event was sent.
  CHECK(r.first_of("output") >= 0);

  // Destroy without stop: stops on its own and reports it.
  maml_destroy(p);
  CHECK(r.wait_for([](const JsonValue &v) { return v.get_string("reason", "") == "stopped"; }, 0) >= 0);
  if (check::failures())
    r.dump();
}

TEST(player_feeds_the_decoder_while_the_start_waits_for_a_picture)
{
  // The queue holds enough to start long before the decoder has anything.
  setenv("MAML_FAKE_START_PACKETS", "12", 1);
  for (int i = 0; i < 5; i++) {
    Recorder r;
    maml_player *p = maml_create(-1, &Recorder::cb, &r);
    CHECK_EQ(maml_open(p, sample_path().c_str(), nullptr, 0, "{\"preroll_ms\": 0}"), MAML_OK);
    CHECK(r.wait_state("buffering", 3000) >= 0);
    int64_t t = mono_us();
    CHECK(r.wait_state("playing", 5000) >= 0);
    CHECK(mono_us() - t < 1000000);
    maml_destroy(p);
  }
  unsetenv("MAML_FAKE_START_PACKETS");
}

TEST(player_open_failure)
{
  Recorder r;
  maml_player *p = maml_create(-1, &Recorder::cb, &r);
  CHECK_EQ(maml_open(p, "/nonexistent.mkv", nullptr, 0, nullptr), MAML_OK);
  CHECK(r.wait_state("error", 3000) >= 0);
  CHECK(r.wait_for([](const JsonValue &v) {
          return v.get_string("type", "") == "error" && !v.get_bool("recoverable", true) &&
                 v.get_int("code", 0) == MAML_ERR_IO;
        }, 0) >= 0);
  CHECK_EQ(maml_play(p), MAML_ERR_STATE);
  CHECK_EQ(maml_stop(p), MAML_OK);
  // A new open after an error works.
  size_t mark = r.size();
  CHECK_EQ(maml_open(p, sample_path().c_str(), nullptr, 9000, nullptr), MAML_OK);
  CHECK(r.wait_state("playing", 5000, mark) >= 0);
  CHECK(r.wait_state("ended", 5000, mark) >= 0);
  maml_destroy(p);
  if (check::failures())
    r.dump();
}

TEST(player_reopen_while_playing)
{
  Recorder r;
  maml_player *p = maml_create(-1, &Recorder::cb, &r);
  CHECK_EQ(maml_open(p, sample_path().c_str(), nullptr, 0, nullptr), MAML_OK);
  CHECK(r.wait_state("playing", 5000) >= 0);
  size_t mark = r.size();
  CHECK_EQ(maml_open(p, sample_path().c_str(), nullptr, 4000, nullptr), MAML_OK);
  int stopped = r.wait_for([](const JsonValue &v) { return v.get_string("reason", "") == "stopped"; }, 3000, mark);
  int opening = r.wait_state("opening", 3000, mark);
  CHECK(stopped >= 0 && opening > stopped);
  CHECK(r.wait_state("playing", 5000, mark) >= 0);
  maml_destroy(p);
}

TEST(player_cleanup)
{
  unlink(sample_path().c_str());
}

CHECK_MAIN()
