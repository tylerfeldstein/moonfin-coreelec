// SPDX-License-Identifier: GPL-2.0-or-later
//
// The fake PCM device of MAML_FAKE_HW=1 (see pcm_sink.h): it takes samples
// in real time on CLOCK_MONOTONIC, at its configured rate (optionally off
// by MAML_FAKE_ALSA_PPM), reports a delay that includes
// MAML_FAKE_ALSA_DELAY_MS, writes every byte it is given to a file, and
// keeps the timeline of its read pointer so a test can ask when a given
// sample is heard.
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "common.h"
#include "hw.h"
#include "json.h"
#include "log.h"
#include "pcm_sink.h"

namespace maml {
namespace audio {
namespace {

class FakeSink;
std::mutex g_m;  // every FakeSink and the registry
FakeSink *g_last = nullptr;
int g_count = 0;

int env_int(const char *name, int def)
{
  const char *e = getenv(name);
  return e && *e ? atoi(e) : def;
}

void record(const JsonObject &o)
{
  std::string s = o.str();
  hw::fake_record("alsa", s.substr(1, s.size() - 2));
}

class FakeSink final : public PcmSink {
 public:
  ~FakeSink() override { close(); }

  int open(const std::string &device) override
  {
    std::lock_guard<std::mutex> l(g_m);
    name_ = device;
    id_ = ++g_count;
    g_last = this;
    delay_ms_ = env_int("MAML_FAKE_ALSA_DELAY_MS", 0);
    ppm_ = env_int("MAML_FAKE_ALSA_PPM", 0);
    can_pause_ = env_int("MAML_FAKE_ALSA_NO_PAUSE", 0) == 0;
    if (const char *dir = getenv("MAML_FAKE_ALSA_DIR")) {
      std::string clean;
      for (char c : device)
        clean += (isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-') ? c : '_';
      path_ = std::string(dir) + "/alsa-" + std::to_string(id_) + "-" + clean.substr(0, 60) + ".raw";
      file_ = fopen(path_.c_str(), "wb");
    }
    state_ = SinkState::Open;
    record(JsonObject().add("event", "open").add("id", id_).add("device", device).add("file", path_));
    return 0;
  }

  std::vector<std::vector<int>> chmaps() override
  {
    std::vector<std::vector<int>> out;
    if (name_.rfind("hdmi", 0) == 0) {
      out.push_back({SND_CHMAP_FL, SND_CHMAP_FR});
    } else if (name_.rfind("surround71", 0) == 0) {
      // The box's TDM-B maps (Playback Channel Map, device 3).
      out.push_back({SND_CHMAP_FL, SND_CHMAP_FR});
      out.push_back({SND_CHMAP_FL, SND_CHMAP_FR, SND_CHMAP_LFE, SND_CHMAP_FC});
      out.push_back({SND_CHMAP_FL, SND_CHMAP_FR, SND_CHMAP_LFE, SND_CHMAP_FC, SND_CHMAP_RL, SND_CHMAP_RR});
      out.push_back({SND_CHMAP_FL, SND_CHMAP_FR, SND_CHMAP_LFE, SND_CHMAP_FC, SND_CHMAP_RL, SND_CHMAP_RR,
                     SND_CHMAP_RLC, SND_CHMAP_RRC});
    }
    return out;
  }

  int configure(const SinkRequest &req, SinkConfig *got) override
  {
    std::lock_guard<std::mutex> l(g_m);
    bool hdmi = name_.rfind("hdmi", 0) == 0;
    bool s71 = name_.rfind("surround71", 0) == 0;
    auto accepts = [&](snd_pcm_format_t f) {
      if (hdmi)
        return f == SND_PCM_FORMAT_S16_LE;
      if (s71)
        return f == SND_PCM_FORMAT_S16_LE || f == SND_PCM_FORMAT_S24_LE;
      return f == SND_PCM_FORMAT_S16_LE || f == SND_PCM_FORMAT_S24_LE || f == SND_PCM_FORMAT_S32_LE;
    };
    snd_pcm_format_t fmt = SND_PCM_FORMAT_UNKNOWN;
    for (snd_pcm_format_t f : req.formats)
      if (accepts(f)) {
        fmt = f;
        break;
      }
    int max_ch = hdmi ? 2 : 8;
    static const int rates[] = {32000, 44100, 48000, 88200, 96000, 128000, 176400, 192000};
    int rate = 0;
    for (int r : rates)
      if (r == req.rate)
        rate = r;
    if (!rate && !req.exact_rate)
      rate = 48000;
    if (fmt == SND_PCM_FORMAT_UNKNOWN || req.channels < 1 || req.channels > max_ch || !rate) {
      record(JsonObject().add("event", "hw_params_refused").add("id", id_).add("channels", req.channels)
                 .add("rate", req.rate));
      return -EINVAL;
    }
    format_ = fmt;
    channels_ = req.channels;
    rate_ = rate;
    frame_bytes_ = snd_pcm_format_physical_width(fmt) / 8 * channels_;
    period_ = static_cast<long>(static_cast<int64_t>(rate) * req.period_us / 1000000);
    buffer_ = static_cast<long>(static_cast<int64_t>(rate) * req.buffer_us / 1000000);
    extra_ = static_cast<double>(delay_ms_) * rate / 1000.0;
    reset_locked();
    state_ = SinkState::Prepared;
    got->device = name_;
    got->format = fmt;
    got->channels = channels_;
    got->rate = rate;
    got->period = period_;
    got->buffer = buffer_;
    got->can_pause = can_pause_;
    char buf[256];
    snprintf(buf, sizeof(buf), "fake sink %s: %s %d ch %d Hz period %ld buffer %ld, delay %d ms, %d ppm%s",
             name_.c_str(), snd_pcm_format_name(fmt), channels_, rate, period_, buffer_, delay_ms_, ppm_,
             can_pause_ ? "" : ", no pause");
    got->dump = buf;
    record(JsonObject().add("event", "hw_params").add("id", id_).add("device", name_)
               .add("format", snd_pcm_format_name(fmt)).add("channels", channels_).add("rate", rate)
               .add("period", static_cast<int64_t>(period_)).add("buffer", static_cast<int64_t>(buffer_))
               .add("can_pause", can_pause_));
    return 0;
  }

  long write(const void *data, long frames) override
  {
    std::lock_guard<std::mutex> l(g_m);
    advance_locked(mono_us());
    if (state_ == SinkState::Xrun)
      return -EPIPE;
    if (state_ != SinkState::Prepared && state_ != SinkState::Running && state_ != SinkState::Paused)
      return -EBADFD;
    long avail = buffer_ - static_cast<long>(appl_ - static_cast<int64_t>(hw_));
    long n = std::min(avail, frames);
    if (n <= 0)
      return -EAGAIN;
    if (file_)
      fwrite(data, static_cast<size_t>(frame_bytes_), static_cast<size_t>(n), file_);
    appl_ += n;
    total_ += n;
    return n;
  }

  int status(SinkStatus *st) override
  {
    std::lock_guard<std::mutex> l(g_m);
    advance_locked(mono_us());
    st->state = state_;
    double queued = static_cast<double>(appl_) - hw_;
    bool live = state_ == SinkState::Running || state_ == SinkState::Paused;
    st->delay = static_cast<long>(queued + (live ? extra_ : 0));
    st->avail = buffer_ - static_cast<long>(queued);
    return 0;
  }

  int start() override
  {
    std::lock_guard<std::mutex> l(g_m);
    if (state_ != SinkState::Prepared)
      return -EBADFD;
    int64_t now = mono_us();
    state_ = SinkState::Running;
    last_ = now;
    point_locked(now);
    record(JsonObject().add("event", "start").add("id", id_).add("appl", appl_).add("hw", static_cast<int64_t>(hw_)));
    return 0;
  }

  int pause(bool on) override
  {
    std::lock_guard<std::mutex> l(g_m);
    if (!can_pause_)
      return -ENOSYS;
    int64_t now = mono_us();
    advance_locked(now);
    if (on && state_ == SinkState::Running) {
      state_ = SinkState::Paused;
    } else if (!on && state_ == SinkState::Paused) {
      state_ = SinkState::Running;
      last_ = now;
      stuck_ = true;  // as the box: running again, but the pointer never moves
    } else {
      return -EBADFD;
    }
    point_locked(now);
    record(JsonObject().add("event", on ? "pause" : "resume").add("id", id_).add("hw", static_cast<int64_t>(hw_)));
    return 0;
  }

  int drop() override
  {
    std::lock_guard<std::mutex> l(g_m);
    advance_locked(mono_us());
    record(JsonObject().add("event", "drop").add("id", id_).add("appl", appl_).add("hw", static_cast<int64_t>(hw_)));
    reset_locked();
    state_ = SinkState::Prepared;
    return 0;
  }

  int prepare() override
  {
    std::lock_guard<std::mutex> l(g_m);
    // After an xrun: the pointers carry on (hw = appl), the stream waits for
    // a start.
    hw_ = static_cast<double>(appl_);
    state_ = SinkState::Prepared;
    return 0;
  }

  void close() override
  {
    std::lock_guard<std::mutex> l(g_m);
    if (file_) {
      fclose(file_);
      file_ = nullptr;
    }
    if (state_ != SinkState::Other)
      record(JsonObject().add("event", "close").add("id", id_).add("frames", total_));
    state_ = SinkState::Other;
    if (g_last == this)
      g_last = nullptr;
  }

  // ---- test access (g_m held)
  bool heard_at_locked(int64_t frame, int64_t *mono)
  {
    int64_t now = mono_us();
    advance_locked(now);
    // Heard when the read pointer passes it, plus the sink's own delay.
    double target = static_cast<double>(frame);
    int64_t extra_us = static_cast<int64_t>(extra_ * 1e6 / rate_);
    for (size_t i = 1; i < pts_.size(); i++) {
      const Point &a = pts_[i - 1], &b = pts_[i];
      if (b.hw >= target && a.hw <= target && b.hw > a.hw) {
        double f = (target - a.hw) / (b.hw - a.hw);
        *mono = a.mono + static_cast<int64_t>(f * static_cast<double>(b.mono - a.mono)) + extra_us;
        return true;
      }
    }
    if (state_ == SinkState::Running && target >= hw_ && target <= static_cast<double>(appl_)) {
      double speed = rate_ * (1.0 + ppm_ / 1e6) / 1e6;  // frames per us
      int64_t base = std::max(now, stall_to_);
      *mono = base + static_cast<int64_t>((target - hw_) / speed) + extra_us;
      return true;
    }
    return false;
  }

  void stall_locked(int ms)
  {
    int64_t now = mono_us();
    advance_locked(now);
    stall_from_ = now;
    stall_to_ = now + static_cast<int64_t>(ms) * 1000;
    record(JsonObject().add("event", "stall").add("id", id_).add("ms", ms));
  }

 private:
  struct Point {
    int64_t mono;
    double hw;
  };

  void reset_locked()
  {
    appl_ = 0;
    hw_ = 0;
    stuck_ = false;
    pts_.clear();
    last_ = mono_us();
  }

  void point_locked(int64_t now)
  {
    if (pts_.size() > 200000)
      pts_.erase(pts_.begin(), pts_.begin() + 100000);
    pts_.push_back({now, hw_});
  }

  // Moves the read pointer to now, splitting at the stall window, and turns
  // an empty buffer into an xrun.
  void advance_locked(int64_t now)
  {
    if (state_ != SinkState::Running || stuck_) {
      last_ = now;
      return;
    }
    double speed = rate_ * (1.0 + ppm_ / 1e6) / 1e6;
    int64_t t = last_;
    while (t < now) {
      int64_t seg_end = now;
      bool stalled = t >= stall_from_ && t < stall_to_;
      if (stalled)
        seg_end = std::min(now, stall_to_);
      else if (stall_from_ > t && stall_from_ < now)
        seg_end = stall_from_;
      if (!stalled) {
        double next = hw_ + (seg_end - t) * speed;
        if (next >= static_cast<double>(appl_)) {
          // Ran dry: the moment it happened is the xrun.
          int64_t at = t + static_cast<int64_t>((static_cast<double>(appl_) - hw_) / speed);
          hw_ = static_cast<double>(appl_);
          point_locked(at);
          state_ = SinkState::Xrun;
          record(JsonObject().add("event", "xrun").add("id", id_).add("appl", appl_));
          last_ = now;
          return;
        }
        hw_ = next;
      }
      t = seg_end;
      point_locked(t);
    }
    last_ = now;
  }

  std::string name_, path_;
  FILE *file_ = nullptr;
  int id_ = 0;
  SinkState state_ = SinkState::Other;
  snd_pcm_format_t format_ = SND_PCM_FORMAT_S16_LE;
  int channels_ = 2, rate_ = 48000, frame_bytes_ = 4;
  long period_ = 0, buffer_ = 0;
  int delay_ms_ = 0, ppm_ = 0;
  bool can_pause_ = true;
  bool stuck_ = false;
  double extra_ = 0;
  int64_t appl_ = 0, total_ = 0;
  double hw_ = 0;
  int64_t last_ = 0;
  int64_t stall_from_ = 0, stall_to_ = 0;
  std::vector<Point> pts_;

};

}  // namespace

std::unique_ptr<PcmSink> create_fake_sink()
{
  return std::make_unique<FakeSink>();
}

bool fake_sink_heard_at(int64_t frame, int64_t *mono)
{
  std::lock_guard<std::mutex> l(g_m);
  return g_last && g_last->heard_at_locked(frame, mono);
}

void fake_sink_stall(int ms)
{
  std::lock_guard<std::mutex> l(g_m);
  if (g_last)
    g_last->stall_locked(ms);
}

int fake_sink_count()
{
  std::lock_guard<std::mutex> l(g_m);
  return g_count;
}

}  // namespace audio
}  // namespace maml
