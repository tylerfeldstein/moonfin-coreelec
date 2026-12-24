// SPDX-License-Identifier: GPL-2.0-or-later
//
// Tests, in the build container.
//
// Part 1, AvSync alone on simulated time: a scripted AudioOut whose clock
// runs at a chosen rate, jumps or is missing; the video pacing loop asks
// schedule_frame and the test checks when each frame would light up
// (release + lead) against when its audio is heard.
//
// Part 2, end to end in real time: the real AudioOut (E-AC-3 passthrough)
// on the fake ALSA sink with an 80 ms sink delay and a sink clock 0.3% fast,
// AvSync, and a video pacing loop at 23.976 fps, driven as the core drives
// them through steady play, pause/resume, seek, audio track switch and a
// display mode switch that stalls the sink for 150 ms. The A/V error of
// every released frame is taken against the fake sink's own record of when
// each sample is heard.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

#include "audio_test_util.h"
#include "av_sync.h"
#include "check.h"
#include "json.h"
#include "mixer.h"
#include "pcm_sink.h"

using namespace maml;
using namespace maml::audio;
using namespace testutil;

namespace {

FILE *g_evidence = nullptr;

void evidence(const JsonObject &o)
{
  std::string s = o.str();
  fprintf(stderr, "EVIDENCE %s\n", s.c_str());
  if (g_evidence) {
    fprintf(g_evidence, "%s\n", s.c_str());
    fflush(g_evidence);
  }
}

constexpr int64_t kFrame = 41708;  // 23.976 fps
constexpr double kHz = 24000.0 / 1001.0;
const int64_t kLead = 2 * static_cast<int64_t>(1e6 / kHz);

// ---------------------------------------------------------------- part 1

// An AudioOut whose clock is scripted on simulated time: audio pts p is
// heard at mono  origin + (p - origin_pts) / rate.
class ScriptedAudio : public AudioOut {
 public:
  int open(const AudioParams &, const ModuleContext &) override { return kOk; }
  int write(const Packet &, int) override { return kOk; }
  void write_eos() override {}
  bool drained() override { return false; }
  void pause(bool) override {}
  void flush() override {}
  bool clock(int64_t *pts, int64_t *mono) override
  {
    if (!valid || now < origin)
      return false;
    *pts = pts_at(now);
    *mono = now;
    return true;
  }
  int64_t delay_us() override { return 0; }
  void close() override {}
  AudioOutInfo info() override { return AudioOutInfo(); }

  int64_t pts_at(int64_t t) const { return origin_pts + static_cast<int64_t>(static_cast<double>(t - origin) * rate); }
  int64_t heard(int64_t pts) const { return origin + static_cast<int64_t>(static_cast<double>(pts - origin_pts) / rate); }

  bool valid = true;
  int64_t now = 0;
  int64_t origin = 0, origin_pts = 0;
  double rate = 1.0;
};

struct Release {
  int64_t pts, at;
};

struct SimResult {
  std::vector<Release> released;
  int dropped = 0;
};

// Runs the pacing loop from frame pts `from` until simulated time `until`.
// Each Wait advances time to *at; a Release is taken at *at.
SimResult simulate(AvSync &s, ScriptedAudio *a, int64_t *t, int64_t until, int64_t *pts,
                   const std::function<void(int64_t)> &on_time = nullptr)
{
  SimResult r;
  int guard = 0;
  while (*t < until && guard++ < 1000000) {
    if (a)
      a->now = *t;
    if (on_time)
      on_time(*t);
    int64_t at = 0;
    AvSync::Decision d = s.schedule_frame(*pts, kFrame, *t, &at);
    if (d == AvSync::Decision::Wait) {
      *t = std::max(at, *t + 1000);
      continue;
    }
    if (d == AvSync::Decision::Drop) {
      s.frame_released(*pts, *t, true);
      r.dropped++;
    } else {
      // The QBUF happens at the intended time (or now, if that passed).
      int64_t when = std::max(at, *t);
      *t = when;
      if (a)
        a->now = when;
      s.frame_released(*pts, when, false);
      r.released.push_back({*pts, when});
    }
    *pts += kFrame;
  }
  return r;
}

struct ErrStats {
  int n = 0;
  double mean = 0, max_abs = 0;
};

// A/V error of releases after `after`: light-up time minus the time its
// audio is heard (+ audio delay). Positive: the picture is late.
ErrStats av_error(const SimResult &r, const ScriptedAudio &a, int64_t after, int64_t delay = 0)
{
  ErrStats e;
  double sum = 0;
  for (const Release &x : r.released) {
    if (x.at < after)
      continue;
    double err = static_cast<double>((x.at + kLead) - (a.heard(x.pts) + delay)) / 1000.0;
    sum += err;
    e.max_abs = std::max(e.max_abs, std::fabs(err));
    e.n++;
  }
  e.mean = e.n ? sum / e.n : 0;
  return e;
}

std::unique_ptr<AvSync> make_sync(AudioOut *a, int64_t start)
{
  auto s = create_av_sync();
  s->reset(start);
  s->set_audio(a);
  s->set_display_refresh(kHz);
  s->set_paused(false);
  return s;
}

}  // namespace

TEST(waits_for_audio_then_follows_it)
{
  ScriptedAudio a;
  a.valid = false;
  int64_t t = 1000000000, pts = 0;
  auto s = make_sync(&a, 0);
  int64_t at;
  a.now = t;
  CHECK(s->schedule_frame(0, kFrame, t, &at) == AvSync::Decision::Wait);
  // Audio starts 300 ms later at pts 0.
  a.valid = true;
  a.origin = t + 300000;
  a.origin_pts = 0;
  SimResult r = simulate(*s, &a, &t, t + 10000000, &pts);
  // The frames due within one release lead of the anchor cannot make it
  // (the first lights up a lead late, the next is dropped), as in Kodi.
  ErrStats first = av_error(r, a, 0);
  ErrStats e = av_error(r, a, a.origin + kLead);
  fprintf(stderr, "  %d released, %d dropped, error mean %.2f max %.2f ms\n", e.n, r.dropped, e.mean, e.max_abs);
  // Every frame lights up with its audio; none before audio began.
  CHECK(e.n > 200);
  CHECK(e.max_abs < 1.0);
  CHECK(first.max_abs < kLead / 1000.0 + 1);
  CHECK(r.dropped <= 2);
  CHECK(r.released.front().at + kLead >= a.origin - 1000);
  CHECK_EQ(s->stats().reanchors, static_cast<uint64_t>(1));
  evidence(JsonObject().add("test", "sim_wait_for_audio").add("released", e.n).add("dropped", r.dropped)
               .add("err_mean_ms", e.mean).add("err_max_ms", e.max_abs)
               .add("reanchors", static_cast<int64_t>(s->stats().reanchors)));
}

TEST(sink_clock_drift_is_followed_by_frame_steps)
{
  for (double ppm : {+1000.0, -1000.0}) {
    ScriptedAudio a;
    int64_t t = 1000000000, pts = 0;
    a.origin = t;
    a.rate = 1.0 + ppm / 1e6;
    auto s = make_sync(&a, 0);
    SimResult r = simulate(*s, &a, &t, t + 120000000, &pts);
    ErrStats e = av_error(r, a, a.origin + kLead);
    SyncStats st = s->stats();
    fprintf(stderr, "  sink %+.0f ppm over 120 s: error mean %.2f max %.2f ms, %llu dropped, %llu reanchors\n", ppm,
            e.mean, e.max_abs, static_cast<unsigned long long>(st.frames_dropped),
            static_cast<unsigned long long>(st.reanchors));
    // 120 ms of drift taken in one-frame steps inside Kodi's -27..+20 ms
    // window (plus the averaging window's lag).
    CHECK(e.max_abs < 32.0);
    CHECK_EQ(st.reanchors, static_cast<uint64_t>(1));
    evidence(JsonObject().add("test", "sim_drift").add("sink_ppm", ppm).add("seconds", 120)
                 .add("err_mean_ms", e.mean).add("err_max_ms", e.max_abs)
                 .add("frames_dropped", static_cast<int64_t>(st.frames_dropped))
                 .add("frames_late", static_cast<int64_t>(st.frames_late))
                 .add("reanchors", static_cast<int64_t>(st.reanchors)));
  }
}

TEST(audio_jump_reanchors_once)
{
  ScriptedAudio a;
  int64_t t = 1000000000, pts = 0;
  a.origin = t;
  auto s = make_sync(&a, 0);
  SimResult r1 = simulate(*s, &a, &t, t + 5000000, &pts);
  // The sink skips 300 ms ahead (audio glitch): audio pts now 300 ms further.
  int64_t jump_at = t;
  a.origin_pts = a.pts_at(t) + 300000;
  a.origin = t;
  SimResult r2 = simulate(*s, &a, &t, t + 5000000, &pts);
  ErrStats e = av_error(r2, a, jump_at + 1000000);
  SyncStats st = s->stats();
  fprintf(stderr, "  after a 300 ms jump: %d dropped, reanchors %llu, error after 1 s mean %.2f max %.2f ms\n",
          r2.dropped, static_cast<unsigned long long>(st.reanchors), e.mean, e.max_abs);
  CHECK_EQ(st.reanchors, static_cast<uint64_t>(2));
  CHECK(r2.dropped >= 5);  // the picture catches up by dropping
  CHECK(e.max_abs < 1.0);
  evidence(JsonObject().add("test", "sim_audio_jump").add("jump_ms", 300).add("dropped", r2.dropped)
               .add("reanchors", static_cast<int64_t>(st.reanchors)).add("err_max_ms_after_1s", e.max_abs));
}

TEST(frames_before_seek_target_drop_at_once)
{
  ScriptedAudio a;
  a.valid = false;
  auto s = create_av_sync();
  s->reset(5000000);
  s->set_audio(&a);
  int64_t at;
  // Paused (as after a seek): frames before the target still drop.
  CHECK(s->schedule_frame(4500000, kFrame, 1000, &at) == AvSync::Decision::Drop);
  CHECK(s->schedule_frame(4958292, kFrame, 1000, &at) == AvSync::Decision::Drop);
  CHECK(s->schedule_frame(4958293, kFrame, 1000, &at) == AvSync::Decision::Wait);
  CHECK(s->schedule_frame(5000000, kFrame, 1000, &at) == AvSync::Decision::Wait);
}

TEST(no_audio_runs_on_video_cadence)
{
  auto s = create_av_sync();
  s->reset(0);
  s->set_audio(nullptr);
  s->set_display_refresh(kHz);
  s->set_paused(false);
  int64_t t = 1000000000, pts = 0;
  SimResult r = simulate(*s, nullptr, &t, t + 5000000, &pts);
  CHECK(r.released.size() > 100);
  int64_t worst = 0;
  for (size_t i = 1; i < r.released.size(); i++)
    worst = std::max<int64_t>(worst, std::llabs((r.released[i].at - r.released[i - 1].at) - kFrame));
  CHECK(worst <= 1);
  CHECK_EQ(r.dropped, 0);
  CHECK_EQ(s->stats().reanchors, static_cast<uint64_t>(1));
}

TEST(audio_that_never_starts_then_takes_over)
{
  ScriptedAudio a;
  a.valid = false;
  int64_t t = 1000000000, pts = 0;
  auto s = make_sync(&a, 0);
  SimResult r1 = simulate(*s, &a, &t, t + 4000000, &pts);
  // 2 s wait, then video on its own.
  CHECK(!r1.released.empty());
  CHECK(r1.released.front().at >= 1000000000 + 2000000);
  // Audio arrives 500 ms behind the picture: handed over to it.
  a.valid = true;
  a.origin = t;
  a.origin_pts = pts - 500000;
  SimResult r2 = simulate(*s, &a, &t, t + 6000000, &pts);
  ErrStats e = av_error(r2, a, a.origin + 1000000);
  fprintf(stderr, "  video-only %zu frames, then audio: error mean %.2f max %.2f ms, reanchors %llu\n",
          r1.released.size(), e.mean, e.max_abs, static_cast<unsigned long long>(s->stats().reanchors));
  CHECK(e.n > 50);
  CHECK(e.max_abs < 1.0);
  CHECK_EQ(s->stats().reanchors, static_cast<uint64_t>(2));
}

TEST(audio_delay_moves_the_picture)
{
  for (int64_t delay : {int64_t{100000}, int64_t{-60000}}) {
    ScriptedAudio a;
    int64_t t = 1000000000, pts = 0;
    a.origin = t;
    auto s = make_sync(&a, 0);
    SimResult r1 = simulate(*s, &a, &t, t + 3000000, &pts);
    int64_t change = t;
    s->set_audio_delay_us(delay);
    SimResult r2 = simulate(*s, &a, &t, t + 5000000, &pts);
    // Positive delay: audio is heard later than the picture, so the picture
    // is released that much later than the audio clock says.
    ErrStats e = av_error(r2, a, change + 500000, delay);
    ErrStats raw = av_error(r2, a, change + 500000, 0);
    fprintf(stderr, "  delay %+lld ms: picture vs audio %.2f ms (wanted %+lld), %d dropped\n",
            static_cast<long long>(delay / 1000), raw.mean, static_cast<long long>(delay / 1000), r2.dropped);
    CHECK(e.max_abs < 1.0);
    evidence(JsonObject().add("test", "sim_audio_delay").add("delay_ms", static_cast<double>(delay) / 1000)
                 .add("picture_minus_audio_ms", raw.mean).add("dropped_on_change", r2.dropped));
  }
}

// ---------------------------------------------------------------- part 2

namespace {

// A clip repeated `loops` times with the timestamps continued.
struct Looped {
  std::vector<Packet> packets;
  ~Looped()
  {
    for (Packet &p : packets)
      av_packet_free(&p.pkt);
  }
  void build(const Clip &c, int loops)
  {
    int64_t len = c.packets.back().pts_us + c.packets.back().duration_us - c.packets.front().pts_us;
    for (int k = 0; k < loops; k++)
      for (const Packet &p : c.packets) {
        Packet q = p;
        q.pkt = av_packet_clone(p.pkt);
        q.pts_us += k * len;
        q.dts_us += k * len;
        packets.push_back(q);
      }
  }
  size_t index_at(int64_t t) const
  {
    for (size_t i = 0; i < packets.size(); i++)
      if (packets[i].pts_us >= t)
        return i;
    return packets.size();
  }
};

class Feeder {
 public:
  void start(AudioOut *a, const Looped *l, size_t from)
  {
    stop();
    stop_ = false;
    th_ = std::thread([=] {
      for (size_t i = from; i < l->packets.size() && !stop_; i++)
        while (!stop_ && a->write(l->packets[i], 50) == kErrAgain) {
        }
    });
  }
  void stop()
  {
    stop_ = true;
    if (th_.joinable())
      th_.join();
  }
  ~Feeder() { stop(); }

 private:
  std::atomic<bool> stop_{false};
  std::thread th_;
};

struct RtRelease {
  int64_t pts, mono;
};

// The video module's pacing loop, in real time, for `ms`.
std::vector<RtRelease> pace(AvSync &s, int64_t *pts, int ms, int *dropped)
{
  std::vector<RtRelease> out;
  int64_t end = mono_us() + static_cast<int64_t>(ms) * 1000;
  while (mono_us() < end) {
    int64_t now = mono_us(), at = 0;
    AvSync::Decision d = s.schedule_frame(*pts, kFrame, now, &at);
    if (d == AvSync::Decision::Wait) {
      int64_t w = std::min(at - now, int64_t{20000});
      if (w > 0)
        std::this_thread::sleep_for(std::chrono::microseconds(w));
      continue;
    }
    if (d == AvSync::Decision::Drop) {
      s.frame_released(*pts, mono_us(), true);
      (*dropped)++;
    } else {
      int64_t w = at - mono_us();
      if (w > 0)
        std::this_thread::sleep_for(std::chrono::microseconds(w));
      int64_t q = mono_us();
      s.frame_released(*pts, q, false);
      out.push_back({*pts, q});
    }
    *pts += kFrame;
  }
  return out;
}

struct Phase {
  std::string name;
  ErrStats err;
  int dropped = 0, released = 0, unmeasured = 0;
};

// Error of every release after `settle_ms` against the fake sink's record:
// light-up time (QBUF + lead) minus when that pts is heard.
Phase measure(const std::string &name, const std::vector<RtRelease> &r, int64_t sink_base_pts, int sink_rate,
              int settle_ms, int dropped)
{
  Phase p;
  p.name = name;
  p.dropped = dropped;
  p.released = static_cast<int>(r.size());
  double sum = 0;
  int64_t t0 = r.empty() ? 0 : r.front().mono + static_cast<int64_t>(settle_ms) * 1000;
  for (const RtRelease &x : r) {
    if (x.mono < t0)
      continue;
    int64_t frame = (x.pts - sink_base_pts) * sink_rate / 1000000, heard;
    if (frame < 0 || !fake_sink_heard_at(frame, &heard)) {
      p.unmeasured++;
      continue;
    }
    double err = static_cast<double>(x.mono + kLead - heard) / 1000.0;
    sum += err;
    p.err.max_abs = std::max(p.err.max_abs, std::fabs(err));
    p.err.n++;
  }
  p.err.mean = p.err.n ? sum / p.err.n : 0;
  fprintf(stderr, "  %-22s released %4d dropped %3d measured %4d: A/V error mean %+6.2f ms, max |%.2f| ms\n",
          name.c_str(), p.released, p.dropped, p.err.n, p.err.mean, p.err.max_abs);
  return p;
}

}  // namespace

TEST(end_to_end_av_sync_on_fake_sink)
{
  if (!exists(media_dir() + "/eac3_51.mkv") || !exists(media_dir() + "/ac3_51.mkv")) {
    fprintf(stderr, "SKIP: clips missing in %s\n", media_dir().c_str());
    return;
  }
  Clip eac3, ac3;
  eac3.open(media_dir() + "/eac3_51.mkv");
  ac3.open(media_dir() + "/ac3_51.mkv");
  Looped le, la;
  le.build(eac3, 12);  // 48 s
  la.build(ac3, 12);
  std::string dir = out_dir() + "/e2e";
  mkdirs(dir);
  clean_dir(dir);
  setenv("MAML_FAKE_ALSA_DIR", dir.c_str(), 1);
  setenv("MAML_FAKE_ALSA_DELAY_MS", "80", 1);
  setenv("MAML_FAKE_ALSA_PPM", "3000", 1);  // the sink's clock 0.3% fast: 3 ms/s against the CPU
  fake_mixer_reset();

  Hooks hooks;
  ModuleContext ctx;
  ctx.hooks = &hooks;
  auto sync = create_av_sync();
  ctx.sync = sync.get();
  auto audio = create_audio_out();
  CHECK_EQ(audio->open(params_for(eac3, PassthroughCaps()), ctx), kOk);
  int rate = audio->info().rate;  // 192000
  Feeder feeder;
  std::vector<Phase> phases;
  int64_t vpts = 0;
  int dropped = 0;

  // Open: preroll paused, then play (core: sync first, then the outputs).
  sync->reset(0);
  sync->set_audio(audio.get());
  sync->set_display_refresh(kHz);
  feeder.start(audio.get(), &le, 0);
  sleep_ms(300);
  sync->set_paused(false);
  audio->pause(false);
  int64_t base = le.packets[0].pts_us;
  auto r = pace(*sync, &vpts, 12000, &dropped);
  phases.push_back(measure("steady 12 s", r, base, rate, 1000, dropped));
  SyncStats st = sync->stats();
  CHECK(st.reanchors == 1);

  // Pause 1 s, resume.
  sync->set_paused(true);
  audio->pause(true);
  int64_t c1 = sync->clock_us();
  sleep_ms(1000);
  int64_t c2 = sync->clock_us();
  CHECK_EQ(c1, c2);
  // The pause dropped the device's buffer: its frame 0 is now the sample the audio clock stands at.
  int64_t paused_mono;
  CHECK(audio->clock(&base, &paused_mono));
  sync->set_paused(false);
  audio->pause(false);
  dropped = 0;
  r = pace(*sync, &vpts, 5000, &dropped);
  phases.push_back(measure("after pause/resume", r, base, rate, 300, dropped));

  // Seek to 30 s: the video decodes from the key frame 500 ms before.
  sync->set_paused(true);
  audio->pause(true);
  feeder.stop();
  audio->flush();
  sync->reset(30000000);
  size_t from = le.index_at(30000000);
  base = le.packets[from].pts_us;
  feeder.start(audio.get(), &le, from);
  sleep_ms(300);
  sync->set_paused(false);
  audio->pause(false);
  vpts = 30000000 - 500000;
  dropped = 0;
  r = pace(*sync, &vpts, 5000, &dropped);
  Phase seek = measure("after seek to 30 s", r, base, rate, 300, dropped);
  CHECK(seek.dropped >= 11);  // the frames before the target
  phases.push_back(seek);
  int64_t pos = vpts;

  // Audio track switch to AC-3 (core: pause, outputs flushed, new track
  // opened at the current position, sync reset there).
  sync->set_paused(true);
  audio->pause(true);
  feeder.stop();
  sync->set_audio(nullptr);
  audio->close();
  audio = create_audio_out();
  CHECK_EQ(audio->open(params_for(ac3, PassthroughCaps()), ctx), kOk);
  int rate2 = audio->info().rate;
  sync->reset(pos);
  sync->set_audio(audio.get());
  from = la.index_at(pos);
  base = la.packets[from].pts_us;
  feeder.start(audio.get(), &la, from);
  sleep_ms(300);
  sync->set_paused(false);
  audio->pause(false);
  dropped = 0;
  r = pace(*sync, &vpts, 5000, &dropped);
  phases.push_back(measure("after track switch", r, base, rate2, 300, dropped));

  // Display mode switch: refresh changes and HDMI re-trains, the sink
  // stalls 150 ms (its samples are heard 150 ms later from then on).
  uint64_t re_before = sync->stats().reanchors;
  sync->set_display_refresh(24.0);
  fake_sink_stall(150);
  dropped = 0;
  r = pace(*sync, &vpts, 5000, &dropped);
  Phase mode = measure("after mode switch", r, base, rate2, 500, dropped);
  phases.push_back(mode);
  CHECK(sync->stats().reanchors > re_before);

  feeder.stop();
  sync->set_audio(nullptr);
  audio->close();
  st = sync->stats();
  for (const Phase &p : phases) {
    CHECK(p.err.n > 50);
    // A resume restarts the device (pause drops its buffer), so it anchors a few ms less exactly than
    // steady play; the sink's 0.3% fast clock adds about 7 ms to the mean of any 5 s phase.
    CHECK(std::fabs(p.err.mean) < (p.name == "after pause/resume" ? 15.0 : 12.0));
    CHECK(p.err.max_abs < 45.0);
  }
  JsonObject ph;
  for (const Phase &p : phases)
    ph.add_raw(p.name.c_str(), JsonObject().add("released", p.released).add("dropped", p.dropped).add("measured", p.err.n)
                       .add("err_mean_ms", p.err.mean).add("err_max_abs_ms", p.err.max_abs).str());
  evidence(JsonObject()
               .add("test", "e2e_av_sync").add("audio", "eac3 then ac3 passthrough, fake sink")
               .add("sink_delay_ms", 80).add("sink_ppm", 3000).add("video_fps", kHz)
               .add("lead_us", kLead).add("frames_released", static_cast<int64_t>(st.frames_released))
               .add("frames_dropped", static_cast<int64_t>(st.frames_dropped))
               .add("frames_late", static_cast<int64_t>(st.frames_late))
               .add("reanchors", static_cast<int64_t>(st.reanchors)).add("av_drift_ms_last", st.av_drift_ms)
               .add_raw("phases", ph.str()));
}

int main(int argc, char **argv)
{
  std::string out = out_dir();
  mkdirs(out);
  setenv("MAML_FAKE_HW", "1", 1);
  setenv("MAML_SYSFS_ROOT", (out + "/sysfs").c_str(), 1);
  setenv("MAML_FAKE_HW_LOG", (out + "/fake-hw.jsonl").c_str(), 1);
  unsetenv("MAML_SYNC_LEAD_US");
  if (const char *ev = getenv("MAML_EVIDENCE_DIR")) {
    mkdirs(ev);
    g_evidence = fopen((std::string(ev) + "/test_sync.jsonl").c_str(), "w");
  }
  av_log_set_level(AV_LOG_ERROR);
  int r = check::run_all(argc, argv);
  if (g_evidence)
    fclose(g_evidence);
  return r;
}
