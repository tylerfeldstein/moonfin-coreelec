// SPDX-License-Identifier: GPL-2.0-or-later
//
// subplay: a test client. Plays a clip through the public
// libmoonfin_aml API (as the shell will), normally with MAML_FAKE_HW=1,
// and records the subtitle events against the position events.
//
//   subplay <url> <subtitle index> <out dir> [--expect cues] [--seek at:to]
//           [--switch at:index] [--options '"key":value,...'] [--seconds s]
//
// Writes <out dir>/events.jsonl: one line per event, {"t": ms since
// maml_open, "pos": the last position event's ms, "e": the event}, every
// bitmap part as <out dir>/bmp_<start_ms>_<part>.pam (RGBA, viewable with
// ffmpeg), and <out dir>/summary.json.
//
// Checks (exit 1 when one fails):
//   - no "error" state;
//   - at least one cue arrived;
//   - every cue arrived before the position reached its start (a cue that
//     starts more than 150 ms behind the position when it arrives is late),
//     except cues already on screen at a seek or switch target;
//   - bitmap parts: buffer size equals the event's width and height, the
//     canvas is set, parts count up from 0;
//   - --expect: the cues of the first pass (up to the first seek or
//     switch) match a list of start[:end][:clear] tokens, comma separated
//     ("500:1500,2000:3000" for text; "1000,2000:clear" for bitmaps, where
//     a show is listed once however many parts it has). end -1 is "until
//     the next cue";
//   - --expect-after: the same for the cues after the seek or switch
//     (a cue on screen at the target is sent again and listed).
// --seek at:to and --switch at:index run at "at" ms after the first
// "playing" state.
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "moonfin_aml.h"

namespace {

std::string field(const std::string &json, const char *key)
{
  std::string k = std::string("\"") + key + "\":";
  size_t p = json.find(k);
  if (p == std::string::npos)
    return std::string();
  p += k.size();
  if (p < json.size() && json[p] == '"') {
    std::string out;
    for (size_t i = p + 1; i < json.size(); i++) {
      if (json[i] == '\\' && i + 1 < json.size()) {
        out += json[++i];
        continue;
      }
      if (json[i] == '"')
        break;
      out += json[i];
    }
    return out;
  }
  size_t e = json.find_first_of(",}]", p);
  return json.substr(p, e == std::string::npos ? std::string::npos : e - p);
}

int64_t num(const std::string &json, const char *key, int64_t def = 0)
{
  std::string v = field(json, key);
  return v.empty() ? def : strtoll(v.c_str(), nullptr, 10);
}

struct Cue {
  int64_t start, end;
  bool clear;
  int64_t pos_at_arrival;
  int64_t t_ms;
};

struct Run {
  std::mutex m;
  FILE *events = nullptr;
  std::string out_dir;
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  int64_t pos = -1;
  std::atomic<bool> playing{false}, done{false}, error{false};
  int64_t playing_at = 0;
  int64_t carry_before = -1;  // cues starting before this are allowed to be behind the position (seek/switch target)
  bool first_pass = true;
  std::vector<Cue> first_cues, after_cues, all_cues;
  int late = 0, bad_parts = 0, bitmaps = 0, headers = 0;
  int64_t last_bitmap_start = -2;
  int expected_part = 0;
  std::vector<std::string> problems;

  int64_t now() const
  {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  }
};

void on_event(void *user, const char *json)
{
  Run *r = static_cast<Run *>(user);
  std::string j(json);
  std::string type = field(j, "type");
  std::lock_guard<std::mutex> l(r->m);
  int64_t t = r->now();
  if (type == "position")
    r->pos = num(j, "ms", r->pos);
  fprintf(r->events, "{\"t\":%lld,\"pos\":%lld,\"e\":%s}\n", static_cast<long long>(t), static_cast<long long>(r->pos),
          json);
  if (type == "state") {
    std::string st = field(j, "state");
    if (st == "playing" && !r->playing.exchange(true))
      r->playing_at = t;
    if (st == "error")
      r->error = true;
    if (st == "ended" || st == "error")
      r->done = true;
    return;
  }
  if (type == "subtitle_text") {
    if (!field(j, "header").empty()) {
      r->headers++;
      return;
    }
    Cue c{num(j, "start_ms"), num(j, "end_ms"), false, r->pos, t};
    if (c.start >= r->carry_before + 200 && r->pos > c.start + 150) {
      r->late++;
      r->problems.push_back("late text cue " + std::to_string(c.start) + " at position " + std::to_string(r->pos));
    }
    r->all_cues.push_back(c);
    (r->first_pass ? r->first_cues : r->after_cues).push_back(c);
    return;
  }
  if (type != "subtitle_bitmap")
    return;
  int64_t start = num(j, "start_ms"), end = num(j, "end_ms");
  int part = static_cast<int>(num(j, "part")), parts = static_cast<int>(num(j, "parts"));
  uintptr_t b = static_cast<uintptr_t>(strtoull(field(j, "buffer").c_str(), nullptr, 10));
  if (start < 0) {  // the clear the core sends when a track is switched off or replaced
    if (b)
      maml_free(reinterpret_cast<void *>(b));
    return;
  }
  bool clear = parts == 0;
  if (!clear) {
    auto *buf = reinterpret_cast<maml_rgba_buffer *>(b);
    int w = static_cast<int>(num(j, "width")), h = static_cast<int>(num(j, "height"));
    if (!buf || buf->width != w || buf->height != h || buf->stride < w * 4 || num(j, "canvas_width") <= 0 ||
        num(j, "canvas_height") <= 0) {
      r->bad_parts++;
      r->problems.push_back("bitmap part at " + std::to_string(start) + " does not match its buffer or has no canvas");
    } else {
      char name[512];
      snprintf(name, sizeof(name), "%s/bmp_%lld_%d.pam", r->out_dir.c_str(), static_cast<long long>(start), part);
      if (FILE *f = fopen(name, "wb")) {
        fprintf(f, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", w, h);
        for (int y = 0; y < h; y++)
          fwrite(buf->data + static_cast<size_t>(y) * buf->stride, 1, static_cast<size_t>(w) * 4, f);
        fclose(f);
      }
    }
    if (start != r->last_bitmap_start)
      r->expected_part = 0;
    if (part != r->expected_part) {
      r->bad_parts++;
      r->problems.push_back("bitmap at " + std::to_string(start) + ": part " + std::to_string(part) + " expected " +
                            std::to_string(r->expected_part));
    }
    r->expected_part = part + 1;
    r->bitmaps++;
    if (buf)
      maml_free(buf);
  }
  bool first_part = clear || part == 0;
  r->last_bitmap_start = start;
  if (!first_part)
    return;
  Cue c{start, end, clear, r->pos, t};
  if (c.start >= r->carry_before + 200 && r->pos > c.start + 150) {
    r->late++;
    r->problems.push_back("late bitmap cue " + std::to_string(c.start) + " at position " + std::to_string(r->pos));
  }
  r->all_cues.push_back(c);
  (r->first_pass ? r->first_cues : r->after_cues).push_back(c);
}

std::string cue_token(const Cue &c, bool with_end)
{
  std::string s = std::to_string(c.start);
  if (with_end)
    s += ":" + std::to_string(c.end);
  if (c.clear)
    s += ":clear";
  return s;
}

}  // namespace

int main(int argc, char **argv)
{
  if (argc < 4) {
    fprintf(stderr,
            "usage: subplay <url> <subtitle index> <out dir> [--expect cues] [--seek at:to] [--switch at:index]\n"
            "               [--options '\"key\":value,...'] [--seconds s]\n");
    return 2;
  }
  std::string url = argv[1];
  int sub = atoi(argv[2]);
  Run run;
  run.out_dir = argv[3];
  std::string expect, expect_after, extra;
  int64_t seek_at = -1, seek_to = 0, switch_at = -1;
  int switch_to = -1;
  double seconds = 0;
  for (int i = 4; i + 1 < argc; i += 2) {
    std::string a = argv[i], v = argv[i + 1];
    if (a == "--expect")
      expect = v;
    else if (a == "--expect-after")
      expect_after = v;
    else if (a == "--seek")
      sscanf(v.c_str(), "%lld:%lld", reinterpret_cast<long long *>(&seek_at), reinterpret_cast<long long *>(&seek_to));
    else if (a == "--switch")
      sscanf(v.c_str(), "%lld:%d", reinterpret_cast<long long *>(&switch_at), &switch_to);
    else if (a == "--options")
      extra = v;
    else if (a == "--seconds")
      seconds = atof(v.c_str());
  }
  mkdir(run.out_dir.c_str(), 0755);
  run.events = fopen((run.out_dir + "/events.jsonl").c_str(), "w");
  if (!run.events) {
    perror("events.jsonl");
    return 1;
  }

  const char *fake = getenv("MAML_FAKE_HW");
  int drm_fd = fake && !strcmp(fake, "1") ? memfd_create("maml-fake-drm", MFD_CLOEXEC) : -1;
  std::string opts = "{\"standalone\":true,\"subtitle\":" + std::to_string(sub) + (extra.empty() ? "" : "," + extra) + "}";
  maml_player *p = maml_create(drm_fd, on_event, &run);
  if (!p || maml_open(p, url.c_str(), nullptr, 0, opts.c_str()) != MAML_OK) {
    fprintf(stderr, "subplay: cannot open %s\n", url.c_str());
    return 1;
  }
  bool seek_done = seek_at < 0, switch_done = switch_at < 0;
  int64_t deadline = 60000;
  while (!run.done && run.now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!run.playing)
      continue;
    int64_t rel;
    {
      std::lock_guard<std::mutex> l(run.m);
      rel = run.now() - run.playing_at;
    }
    if (!seek_done && rel >= seek_at) {
      seek_done = true;
      {
        std::lock_guard<std::mutex> l(run.m);
        run.first_pass = false;
        run.carry_before = seek_to;
      }
      maml_seek(p, seek_to);
    }
    if (!switch_done && rel >= switch_at) {
      switch_done = true;
      {
        std::lock_guard<std::mutex> l(run.m);
        run.first_pass = false;
        run.carry_before = run.pos;
      }
      maml_set_subtitle_track(p, switch_to);
    }
    if (seconds > 0 && rel >= seconds * 1000)
      break;
  }
  maml_stop(p);
  maml_destroy(p);
  if (drm_fd >= 0)
    close(drm_fd);

  std::lock_guard<std::mutex> l(run.m);
  fclose(run.events);
  // With ends: compare start:end; a bitmap list compares start[:clear].
  auto tokens = [](const std::vector<Cue> &cues, const std::string &want) {
    bool with_end = want.find(':') != std::string::npos && want.find(":clear") == std::string::npos;
    std::string got;
    for (const Cue &c : cues)
      got += (got.empty() ? "" : ",") + cue_token(c, with_end);
    return got;
  };
  std::string got = tokens(run.first_cues, expect), got_after = tokens(run.after_cues, expect_after);
  bool expect_ok = (expect.empty() || got == expect) && (expect_after.empty() || got_after == expect_after);
  if (!expect.empty() && got != expect)
    run.problems.push_back("first pass cues \"" + got + "\", expected \"" + expect + "\"");
  if (!expect_after.empty() && got_after != expect_after)
    run.problems.push_back("cues after the seek or switch \"" + got_after + "\", expected \"" + expect_after + "\"");
  if (run.error)
    run.problems.push_back("state error");
  if (run.all_cues.empty())
    run.problems.push_back("no cue arrived");

  // Lead time: how far ahead of its start each cue arrived (position ms).
  int64_t min_lead = INT64_MAX;
  for (const Cue &c : run.all_cues)
    if (c.start >= run.carry_before + 200 && c.pos_at_arrival >= 0)
      min_lead = std::min(min_lead, c.start - c.pos_at_arrival);
  std::ostringstream s;
  s << "{\"url\":\"" << url << "\",\"subtitle\":" << sub << ",\"cues\":" << run.all_cues.size()
    << ",\"first_pass\":\"" << got << "\",\"expect\":\"" << expect << "\",\"after\":\"" << got_after
    << "\",\"expect_after\":\"" << expect_after << "\",\"expect_ok\":" << (expect_ok ? "true" : "false")
    << ",\"bitmap_parts\":" << run.bitmaps << ",\"ass_headers\":" << run.headers << ",\"late\":" << run.late
    << ",\"bad_parts\":" << run.bad_parts
    << ",\"min_lead_ms\":" << (min_lead == INT64_MAX ? -1 : min_lead) << ",\"problems\":[";
  for (size_t i = 0; i < run.problems.size(); i++)
    s << (i ? "," : "") << "\"" << run.problems[i] << "\"";
  s << "],\"ok\":" << (run.problems.empty() ? "true" : "false") << "}";
  printf("%s\n", s.str().c_str());
  if (FILE *f = fopen((run.out_dir + "/summary.json").c_str(), "w")) {
    fprintf(f, "%s\n", s.str().c_str());
    fclose(f);
  }
  return run.problems.empty() ? 0 : 1;
}
