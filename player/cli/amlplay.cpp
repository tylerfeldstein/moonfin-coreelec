// SPDX-License-Identifier: GPL-2.0-or-later
//
// amlplay: a command-line program over the libmoonfin_aml C API,
// to play without Flutter.
//
//   amlplay <url> [--start ms] [--audio n] [--sub n] [--seek-script file]
//           [--dump-tracks] [--headers json] [--options json] [--seconds s]
//           [--rect x,y,w,h] [--no-drm] [--drm-device path]
//
// Every event is printed on stdout as one JSON line, exactly as the player
// sent it. amlplay's own messages go to stderr, prefixed "amlplay:".
//
// DRM: amlplay opens /dev/dri/card0 and takes DRM master, as the contract
// says (moonfin_aml.h); that fails while Kodi or a shell holds the display.
// --no-drm passes -1 (no display or Dolby Vision control: for track dumps
// and tests). The player is told it is standalone (it may take the primary
// plane off the CRTC).
//
// MAML_FAKE_HW=1 (src/internal/hw.h): no device is opened. amlplay passes a
// placeholder fd (a memfd named "maml-fake-drm") in place of the DRM master
// fd, so the display and Dolby Vision paths run against the modules' fake
// DRM layers; --no-drm still passes -1. MAML_SYSFS_ROOT and
// MAML_FAKE_HW_LOG are read by the library.
//
// Seek script: one command per line, "<ms> <command> [args]", where ms
// counts from the first "playing" state; '#' starts a comment. Commands:
//   play | pause | seek <ms> | seek <+ms|-ms> | audio <index> | sub <index|-1> |
//   rect <x> <y> <w> <h> | speed <f> | delay <ms> | state | stop
// "seek +60000" and "seek -60000" are relative to the last position event
// (position plus drift); the target is never below 0.
// "stop" ends the run (as does the end of the title, a fatal error,
// --seconds, SIGINT and SIGTERM; each of them calls maml_stop so the box is
// put back).
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "moonfin_aml.h"

namespace {

std::atomic<bool> g_signal{false};
void on_signal(int)
{
  g_signal = true;
}

struct Options {
  std::string url;
  int64_t start_ms = 0;
  int audio = -1;
  int sub = -1;
  std::string script;
  bool dump_tracks = false;
  std::string headers;
  std::string extra_options;
  double seconds = 0;
  bool rect_set = false;
  int rect[4] = {0, 0, 0, 0};
  bool no_drm = false;
  std::string drm_device = "/dev/dri/card0";
};

void usage()
{
  fprintf(stderr,
          "usage: amlplay <url> [--start ms] [--audio n] [--sub n] [--seek-script file]\n"
          "               [--dump-tracks] [--headers json] [--options json] [--seconds s]\n"
          "               [--rect x,y,w,h] [--no-drm] [--drm-device path]\n");
}

bool parse(int argc, char **argv, Options &o)
{
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() -> const char * { return i + 1 < argc ? argv[++i] : nullptr; };
    const char *v = nullptr;
    if (a == "--start" && (v = next()))
      o.start_ms = atoll(v);
    else if (a == "--audio" && (v = next()))
      o.audio = atoi(v);
    else if (a == "--sub" && (v = next()))
      o.sub = atoi(v);
    else if (a == "--seek-script" && (v = next()))
      o.script = v;
    else if (a == "--dump-tracks")
      o.dump_tracks = true;
    else if (a == "--headers" && (v = next()))
      o.headers = v;
    else if (a == "--options" && (v = next()))
      o.extra_options = v;
    else if (a == "--seconds" && (v = next()))
      o.seconds = atof(v);
    else if (a == "--rect" && (v = next())) {
      if (sscanf(v, "%d,%d,%d,%d", &o.rect[0], &o.rect[1], &o.rect[2], &o.rect[3]) != 4)
        return false;
      o.rect_set = true;
    } else if (a == "--no-drm")
      o.no_drm = true;
    else if (a == "--drm-device" && (v = next()))
      o.drm_device = v;
    else if (a == "-h" || a == "--help")
      return false;
    else if (!a.empty() && a[0] != '-' && o.url.empty())
      o.url = a;
    else
      return false;
  }
  return !o.url.empty();
}

struct ScriptLine {
  int64_t at_ms;
  std::string cmd;
  std::vector<std::string> args;
  int line;
};

bool load_script(const std::string &path, std::vector<ScriptLine> &out)
{
  std::ifstream f(path);
  if (!f)
    return false;
  std::string line;
  int n = 0;
  while (std::getline(f, line)) {
    n++;
    size_t hash = line.find('#');
    if (hash != std::string::npos)
      line.resize(hash);
    std::istringstream is(line);
    ScriptLine s;
    s.line = n;
    if (!(is >> s.at_ms))
      continue;
    if (!(is >> s.cmd)) {
      fprintf(stderr, "amlplay: script line %d: no command\n", n);
      return false;
    }
    std::string arg;
    while (is >> arg)
      s.args.push_back(arg);
    out.push_back(s);
  }
  return true;
}

// Small string scans of the event JSON: amlplay only needs a few fields and
// links nothing but the public API.
std::string field(const std::string &json, const char *key)
{
  std::string k = std::string("\"") + key + "\":";
  size_t p = json.find(k);
  if (p == std::string::npos)
    return "";
  p += k.size();
  if (p < json.size() && json[p] == '"') {
    size_t e = p + 1;
    while (e < json.size() && json[e] != '"') {
      if (json[e] == '\\')
        e++;
      e++;
    }
    return json.substr(p + 1, e - p - 1);
  }
  size_t e = json.find_first_of(",}]", p);
  return json.substr(p, e == std::string::npos ? std::string::npos : e - p);
}

struct Shared {
  std::mutex m;
  std::atomic<bool> playing_seen{false};
  std::atomic<int64_t> playing_since_ms{0};
  std::atomic<bool> done{false};
  std::atomic<bool> fatal{false};
  std::atomic<bool> tracks_seen{false};
  std::atomic<bool> video_seen{false};
  std::atomic<bool> probed{false};
  std::atomic<int64_t> last_position_ms{-1};
  std::string tracks_json, video_json, duration_json;
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
};

int64_t now_ms(const Shared &s)
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s.t0).count();
}

void on_event(void *user, const char *json)
{
  auto *s = static_cast<Shared *>(user);
  std::string j(json);
  {
    std::lock_guard<std::mutex> l(s->m);
    fprintf(stdout, "%s\n", json);
    fflush(stdout);
  }
  std::string type = field(j, "type");
  if (type == "state") {
    std::string st = field(j, "state");
    if (st == "playing" && !s->playing_seen.exchange(true))
      s->playing_since_ms = now_ms(*s);
    if (st == "ended") {
      if (field(j, "reason") == "probed")
        s->probed = true;
      s->done = true;
    }
    if (st == "error") {
      s->fatal = true;
      s->done = true;
    }
  } else if (type == "tracks") {
    std::lock_guard<std::mutex> l(s->m);
    s->tracks_json = j;
    s->tracks_seen = true;
  } else if (type == "video") {
    std::lock_guard<std::mutex> l(s->m);
    s->video_json = j;
    s->video_seen = true;
  } else if (type == "position") {
    std::string ms = field(j, "ms");
    if (!ms.empty())
      s->last_position_ms = atoll(ms.c_str());
  } else if (type == "duration") {
    std::lock_guard<std::mutex> l(s->m);
    s->duration_json = j;
  } else if (type == "subtitle_bitmap") {
    std::string b = field(j, "buffer");
    if (!b.empty() && b != "0")
      maml_free(reinterpret_cast<void *>(static_cast<uintptr_t>(strtoull(b.c_str(), nullptr, 10))));
  }
}

// Human-readable track table for --dump-tracks (stderr; stdout keeps the
// JSON events).
void print_tracks(const Shared &s)
{
  auto list = [&](const char *kind) {
    std::string key = std::string("\"") + kind + "\":[";
    size_t p = s.tracks_json.find(key);
    if (p == std::string::npos)
      return;
    p += key.size();
    int depth = 0;
    size_t start = p;
    for (size_t i = p; i < s.tracks_json.size(); i++) {
      char c = s.tracks_json[i];
      if (c == '{') {
        if (depth == 0)
          start = i;
        depth++;
      } else if (c == '}') {
        depth--;
        if (depth == 0) {
          std::string t = s.tracks_json.substr(start, i - start + 1);
          fprintf(stderr, "amlplay:   %-8s #%-3s %-18s %-14s lang=%-4s ch=%-2s %s%s%s\"%s\"\n", kind,
                  field(t, "index").c_str(), field(t, "codec").c_str(), field(t, "profile").c_str(),
                  field(t, "language").c_str(), field(t, "channels").c_str(),
                  field(t, "default") == "true" ? "default " : "", field(t, "forced") == "true" ? "forced " : "",
                  field(t, "bitmap") == "true" ? "bitmap " : "", field(t, "title").c_str());
        }
      } else if (c == ']' && depth == 0) {
        break;
      }
    }
  };
  fprintf(stderr, "amlplay: duration %s ms\n", field(s.duration_json, "ms").c_str());
  list("video");
  list("audio");
  list("subtitle");
  if (!s.video_json.empty())
    fprintf(stderr, "amlplay: video %s %s %sx%s %s fps, dv_profile %s level %s, el_present %s, fel %s (%s), hdr %s\n",
            field(s.video_json, "codec").c_str(), field(s.video_json, "profile").c_str(),
            field(s.video_json, "width").c_str(), field(s.video_json, "height").c_str(),
            field(s.video_json, "frame_rate").c_str(), field(s.video_json, "dv_profile").c_str(),
            field(s.video_json, "dv_level").c_str(), field(s.video_json, "el_present").c_str(),
            field(s.video_json, "fel").c_str(), field(s.video_json, "fel_source").c_str(),
            field(s.video_json, "hdr_type").c_str());
}

int run_command(maml_player *p, const ScriptLine &c, Shared &s)
{
  auto arg = [&](size_t i) -> const char * { return i < c.args.size() ? c.args[i].c_str() : "0"; };
  int r = MAML_OK;
  if (c.cmd == "play")
    r = maml_play(p);
  else if (c.cmd == "pause")
    r = maml_pause(p);
  else if (c.cmd == "seek") {
    const char *a = arg(0);
    int64_t target = atoll(a);
    if (a[0] == '+' || a[0] == '-') {
      int64_t pos = s.last_position_ms.load();
      target = std::max<int64_t>(0, (pos < 0 ? 0 : pos) + target);
      fprintf(stderr, "amlplay: relative seek %s from %lld ms to %lld ms\n", a, static_cast<long long>(pos),
              static_cast<long long>(target));
    }
    r = maml_seek(p, target);
  }
  else if (c.cmd == "audio")
    r = maml_set_audio_track(p, atoi(arg(0)));
  else if (c.cmd == "sub")
    r = maml_set_subtitle_track(p, atoi(arg(0)));
  else if (c.cmd == "rect")
    r = maml_set_video_rect(p, atoi(arg(0)), atoi(arg(1)), atoi(arg(2)), atoi(arg(3)));
  else if (c.cmd == "speed")
    r = maml_set_speed(p, atof(arg(0)));
  else if (c.cmd == "delay")
    r = maml_set_audio_delay_ms(p, atoi(arg(0)));
  else if (c.cmd == "state") {
    char *st = maml_get_state_json(p);
    std::lock_guard<std::mutex> l(s.m);
    fprintf(stdout, "{\"type\":\"amlplay_state\",\"state\":%s}\n", st ? st : "null");
    fflush(stdout);
    maml_free(st);
  } else if (c.cmd == "stop")
    s.done = true;
  else {
    fprintf(stderr, "amlplay: script line %d: unknown command %s\n", c.line, c.cmd.c_str());
    return MAML_ERR_INVALID;
  }
  fprintf(stderr, "amlplay: t+%lld ms script line %d: %s -> %d\n", static_cast<long long>(c.at_ms), c.line,
          c.cmd.c_str(), r);
  return r;
}

}  // namespace

int main(int argc, char **argv)
{
  Options o;
  if (!parse(argc, argv, o)) {
    usage();
    return 2;
  }
  std::vector<ScriptLine> script;
  if (!o.script.empty() && !load_script(o.script, script)) {
    fprintf(stderr, "amlplay: cannot read seek script %s\n", o.script.c_str());
    return 2;
  }

  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
  signal(SIGHUP, on_signal);
  signal(SIGPIPE, SIG_IGN);

  const char *fake_env = getenv("MAML_FAKE_HW");
  bool fake_hw = fake_env && (!strcmp(fake_env, "1") || !strcasecmp(fake_env, "true") || !strcasecmp(fake_env, "yes"));
  int drm_fd = -1;
  bool drm_master = false;
  if (fake_hw && !o.no_drm && !o.dump_tracks) {
    drm_fd = memfd_create("maml-fake-drm", MFD_CLOEXEC);
    if (drm_fd < 0) {
      fprintf(stderr, "amlplay: memfd_create: %s\n", strerror(errno));
      return 1;
    }
    fprintf(stderr, "amlplay: MAML_FAKE_HW=1: placeholder DRM fd %d, no device opened\n", drm_fd);
  } else if (!o.no_drm && !o.dump_tracks) {
    drm_fd = open(o.drm_device.c_str(), O_RDWR | O_CLOEXEC);
    if (drm_fd < 0) {
      fprintf(stderr, "amlplay: cannot open %s: %s (use --no-drm)\n", o.drm_device.c_str(), strerror(errno));
      return 1;
    }
    if (drmSetMaster(drm_fd) != 0 && !drmIsMaster(drm_fd)) {
      fprintf(stderr, "amlplay: DRM master not available on %s (is Kodi or a shell running?); use --no-drm\n",
              o.drm_device.c_str());
      close(drm_fd);
      return 1;
    }
    drm_master = true;
  }

  std::string opts = "{\"standalone\":true,\"audio\":" + std::to_string(o.audio) +
                     ",\"subtitle\":" + std::to_string(o.sub);
  if (o.dump_tracks)
    opts += ",\"probe_only\":true";
  if (!o.extra_options.empty()) {
    size_t a = o.extra_options.find('{');
    size_t b = o.extra_options.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b < a) {
      fprintf(stderr, "amlplay: --options must be a JSON object\n");
      return 2;
    }
    std::string inner = o.extra_options.substr(a + 1, b - a - 1);
    if (inner.find_first_not_of(" \t\r\n") != std::string::npos)
      opts += "," + inner;
  }
  opts += "}";

  Shared s;
  maml_player *p = maml_create(drm_fd, on_event, &s);
  if (!p) {
    fprintf(stderr, "amlplay: maml_create failed\n");
    return 1;
  }
  if (o.rect_set)
    maml_set_video_rect(p, o.rect[0], o.rect[1], o.rect[2], o.rect[3]);
  int r = maml_open(p, o.url.c_str(), o.headers.empty() ? nullptr : o.headers.c_str(), o.start_ms, opts.c_str());
  if (r != MAML_OK) {
    fprintf(stderr, "amlplay: maml_open -> %d\n", r);
    maml_destroy(p);
    if (drm_fd >= 0)
      close(drm_fd);
    return 1;
  }

  size_t next = 0;
  while (!s.done && !g_signal) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!s.playing_seen)
      continue;
    int64_t rel = now_ms(s) - s.playing_since_ms;
    while (next < script.size() && script[next].at_ms <= rel && !s.done)
      run_command(p, script[next++], s);
    if (o.seconds > 0 && rel >= static_cast<int64_t>(o.seconds * 1000)) {
      fprintf(stderr, "amlplay: %.1f s played, stopping\n", o.seconds);
      break;
    }
  }
  if (g_signal)
    fprintf(stderr, "amlplay: signal, stopping\n");

  if (o.dump_tracks)
    print_tracks(s);
  maml_stop(p);
  maml_destroy(p);
  if (drm_fd >= 0) {
    if (drm_master)
      drmDropMaster(drm_fd);
    close(drm_fd);
  }
  bool ok = !s.fatal && (!o.dump_tracks || (s.tracks_seen && s.probed));
  fprintf(stderr, "amlplay: exit %s\n", ok ? "ok" : "with error");
  return ok ? 0 : 1;
}
