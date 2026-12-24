// SPDX-License-Identifier: GPL-2.0-or-later
//
// AudioOut (src/internal/audio_out.h): passthrough as IEC 61937 or
// PCM decode, the ALSA device and mixer routing of the AM9 Pro, and the
// audio clock.
//
// Port of an earlier test program (TrueHD and DTS-HD MA on surround71 / hw 3
// TDM-B 8 ch 192 kHz, E-AC-3 on hdmi: / hw 0 SPDIF-B, mixer routing before
// every open, LPCM Playback Volume 255,255). The route, mixer order and ALSA
// parameters follow CoreELEC Kodi (notice in audio_route.h).
//
// Data path: write() packs (IecPacker) or decodes (PcmDecoder) a packet
// into sink frames and appends them to a byte queue (at most kQueueMs). An
// output thread moves the queue into ALSA without blocking, starts the PCM
// explicitly once it holds half a buffer and the output is not paused, and
// recovers from xruns. While paused it still fills the ALSA buffer, so a
// resume is heard at once.
//
// Clock: every sink frame has a media time through an anchor list (output
// frame index -> pts; a new anchor at the first packet after open or flush
// and at every timestamp jump). The output thread samples the sink status
// at most every kTickMs: played = frames written - delay. clock() maps the
// played position, moved forward at the nominal rate since the sample.
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include <pthread.h>

extern "C" {
#include <libavcodec/avcodec.h>
}

#include "audio_out.h"
#include "audio_route.h"
#include "hw.h"
#include "iec_packer.h"
#include "json.h"
#include "log.h"
#include "mixer.h"
#include "pcm_decoder.h"
#include "pcm_sink.h"

namespace maml {
namespace {

using namespace audio;

const char *TAG = "audio";

constexpr int kQueueMs = 400;     // byte queue in front of ALSA
constexpr int kTickMs = 4;        // output thread wake-up
constexpr int64_t kJumpPassthroughUs = 150000;  // timestamp jump that re-anchors (muxer holds up to one burst)
constexpr int64_t kJumpPcmUs = 20000;

constexpr int64_t kStarvedUs = 100000;  // without data this long: no clock

struct Anchor {
  int64_t pos;  // sink frame index since the last flush
  int64_t pts;  // media time of that frame, us
};

class AmlAudioOut final : public AudioOut {
 public:
  ~AmlAudioOut() override { close(); }

  int open(const AudioParams &p, const ModuleContext &ctx) override;
  int write(const Packet &packet, int timeout_ms) override;
  void write_eos() override;
  bool drained() override;
  void pause(bool paused) override;
  void flush() override;
  bool clock(int64_t *pts_us, int64_t *mono_us) override;
  int64_t delay_us() override;
  void close() override;
  AudioOutInfo info() override;

 private:
  int open_sink(const std::string &device, const SinkRequest &req);
  void apply_routing();
  void report_output();
  void thread_main();
  void service_locked();
  void handle_xrun_locked(const char *where);
  void snapshot_locked(const SinkStatus &st, int64_t now);
  double played_locked(int64_t now) const;
  int64_t map_locked(double pos) const;
  void anchor_locked(int64_t pts, int64_t threshold_us);
  void push_locked(const uint8_t *data, size_t bytes);
  void reset_counters_locked();

  // Set at open, then read-only.
  ModuleContext ctx_;
  AudioParams params_;
  Route route_;
  SinkConfig cfg_;
  size_t frame_bytes_ = 4;
  size_t cap_bytes_ = 0;
  bool fake_ = false;
  bool opened_ = false;

  // Feeder side (write/flush/close never run at the same time).
  std::unique_ptr<IecPacker> packer_;
  std::unique_ptr<PcmDecoder> decoder_;
  std::vector<uint8_t> conv_;
  std::vector<DecodedChunk> chunks_;
  uint64_t rejected_ = 0;

  std::unique_ptr<Mixer> mixer_;

  // Shared with the output thread (m_).
  mutable std::mutex m_;
  std::condition_variable wake_;   // output thread
  std::condition_variable space_;  // write() waiting for queue room
  std::unique_ptr<PcmSink> sink_;
  std::deque<uint8_t> queue_;
  std::deque<uint8_t> history_;  // last bytes given to ALSA, put back by a pause
  size_t history_cap_ = 0;
  int64_t queued_total_ = 0;  // frames put into the queue since flush
  int64_t written_ = 0;       // frames given to ALSA since flush
  std::deque<Anchor> anchors_;
  bool paused_ = true;
  bool started_ = false;
  bool eos_ = false;
  bool drained_ = false;
  bool quit_ = false;
  bool dead_ = false;
  bool have_clock_ = false;
  double snap_played_ = 0;
  int64_t snap_mono_ = 0;
  bool snap_running_ = false;
  AudioOutInfo info_;
  std::thread thread_;
};

// ---------------------------------------------------------------- open

int AmlAudioOut::open_sink(const std::string &device, const SinkRequest &req)
{
  int r = sink_->open(device);
  if (r < 0) {
    MAML_LOGW(TAG, "pcm open '%s': %s", device.c_str(), snd_strerror(r));
    return r;
  }
  r = sink_->configure(req, &cfg_);
  if (r < 0) {
    MAML_LOGW(TAG, "pcm '%s': parameters refused: %s", device.c_str(), snd_strerror(r));
    sink_->close();
    return r;
  }
  return 0;
}

void AmlAudioOut::apply_routing()
{
  // Kodi's order (AESinkALSA.cpp aml_configure_simple_control): source
  // select, then the codec enum to SPDIF-B, I2S-to-HDMITX and SPDIF-A.
  mixer_->set_enum(kCtlSourceSelect, route_.source);
  mixer_->set_enum_index(kCtlSpdifBFormat, static_cast<long>(route_.codec));
  mixer_->set_enum_index(kCtlI2sFormat, static_cast<long>(route_.codec));
  mixer_->set_enum_index(kCtlSpdifFormat, static_cast<long>(route_.codec));
  if (route_.via_softvol) {
    std::vector<long> vol;
    if (mixer_->get_ints(kCtlLpcmVolume, &vol)) {
      bool full = !vol.empty();
      for (long v : vol)
        full &= v == 255;
      std::string s;
      for (long v : vol)
        s += (s.empty() ? "" : ",") + std::to_string(v);
      if (route_.passthrough && !full) {
        // softvol scales the bitstream unless it is at 0 dB: set it for the
        // time of this output (put back at close).
        MAML_LOGW(TAG, "LPCM Playback Volume reads %s: setting 255,255 for a bit-exact bitstream", s.c_str());
        mixer_->set_ints(kCtlLpcmVolume, std::vector<long>(vol.size(), 255));
      } else {
        MAML_LOGI(TAG, "LPCM Playback Volume reads %s", s.c_str());
      }
    } else {
      MAML_LOGW(TAG, "LPCM Playback Volume not found");
    }
  }
}

int AmlAudioOut::open(const AudioParams &p, const ModuleContext &ctx)
{
  ctx_ = ctx;
  params_ = p;
  const AVCodecParameters *cp = p.codecpar;
  if (!cp)
    return MAML_ERR_INVALID;
  fake_ = hw::fake();
  const char *alsa_mode = getenv("MAML_FAKE_ALSA");
  bool real_alsa = !fake_ || (alsa_mode && strcmp(alsa_mode, "real") == 0);
  sink_ = real_alsa ? create_alsa_sink() : create_fake_sink();
  mixer_ = fake_ ? create_fake_mixer() : create_alsa_mixer();

  const SinkCaps sink = read_sink_caps();
  route_ = choose_route(cp, allowed_formats(p.passthrough, sink));
  ChannelPlan plan;
  if (!route_.passthrough) {
    decoder_ = std::make_unique<PcmDecoder>();
    int r = decoder_->open(cp, p.time_base);
    if (r != 0)
      return r;
    // The device's channel maps are known only once it is open, but the
    // routing goes first (Kodi does the same from the legacy layout): plan
    // with the box's TDM-B maps, then again with what the device reports.
    plan = plan_channels(cp->ch_layout, maps_for_sink(box_tdm_b_chmaps(), sink));
    route_ = pcm_route(plan.sink_channels, cp->sample_rate > 0 ? cp->sample_rate : 48000);
  }
  std::string device = p.device_override.empty() ? route_.device : p.device_override;

  if (!mixer_->open(kMixerCard))
    MAML_LOGW(TAG, "mixer %s not available: no HDMI routing written", kMixerCard);
  else
    apply_routing();

  SinkRequest req;
  req.period_us = 50000;
  req.buffer_us = 200000;
  int r = -ENODEV;
  if (route_.passthrough) {
    req.formats = {SND_PCM_FORMAT_S16_LE};
    req.channels = route_.channels;
    req.rate = route_.rate;
    req.exact_rate = true;
    // Kodi tries the name with the AES arguments, then without
    // (AESinkALSA.cpp TryDeviceWithParams).
    if (route_.aes && p.device_override.empty())
      r = open_sink(device + aes_suffix(route_), req);
    if (r < 0)
      r = open_sink(device, req);
  } else {
    r = sink_->open(device);
    if (r == 0) {
      std::vector<std::vector<int>> maps = maps_for_sink(sink_->chmaps(), sink);
      if (!maps.empty()) {
        ChannelPlan again = plan_channels(cp->ch_layout, maps);
        if ((again.sink_channels > 2) != (plan.sink_channels > 2)) {
          route_ = pcm_route(again.sink_channels, route_.rate);
          apply_routing();
        }
        plan = again;
      }
      req.formats = {SND_PCM_FORMAT_S32_LE, SND_PCM_FORMAT_S24_LE, SND_PCM_FORMAT_S16_LE};
      req.channels = plan.sink_channels;
      req.rate = route_.rate;
      req.exact_rate = false;
      r = sink_->configure(req, &cfg_);
      if (r < 0) {
        MAML_LOGW(TAG, "pcm '%s': parameters refused: %s", device.c_str(), snd_strerror(r));
        sink_->close();
      }
    } else {
      MAML_LOGW(TAG, "pcm open '%s': %s", device.c_str(), snd_strerror(r));
    }
  }
  if (r < 0) {
    if (mixer_)
      mixer_->restore();
    return MAML_ERR_DEVICE;
  }
  if (!route_.passthrough) {
    route_.channels = cfg_.channels;
    route_.rate = cfg_.rate;
    decoder_->set_output(plan.sink_map, cfg_.format, cfg_.rate);
  } else {
    packer_ = std::make_unique<IecPacker>();
    int pr = packer_->open(cp, p.time_base, route_.dtshd_rate);
    if (pr < 0) {
      MAML_LOGW(TAG, "spdif muxer refuses %s: %s", avcodec_get_name(cp->codec_id), av_err2str(pr));
      sink_->close();
      mixer_->restore();
      return MAML_ERR_UNSUPPORTED;
    }
  }

  frame_bytes_ = static_cast<size_t>(snd_pcm_format_physical_width(cfg_.format) / 8 * cfg_.channels);
  cap_bytes_ = static_cast<size_t>(cfg_.rate) * frame_bytes_ * kQueueMs / 1000;
  history_cap_ = static_cast<size_t>(cfg_.buffer + cfg_.period) * frame_bytes_;
  info_.format = route_.passthrough ? route_.format : std::string("pcm");
  info_.passthrough = route_.passthrough;
  info_.device = cfg_.device;
  info_.rate = cfg_.rate;
  info_.channels = cfg_.channels;
  info_.underruns = 0;

  MAML_LOGI(TAG,
            "stream %d %s (profile %d, %d Hz, %d ch) -> %s on '%s', %d ch x %d Hz %s, period %ld, buffer %ld, "
            "hardware pause %s (not used), source %s, codec enum %d '%s'%s",
            p.stream_index, avcodec_get_name(cp->codec_id), cp->profile, cp->sample_rate, cp->ch_layout.nb_channels,
            route_.passthrough ? (route_.format + " passthrough").c_str() : "pcm decode", cfg_.device.c_str(),
            cfg_.channels, cfg_.rate, snd_pcm_format_name(cfg_.format), cfg_.period, cfg_.buffer,
            cfg_.can_pause ? "yes" : "no", route_.source.c_str(), static_cast<int>(route_.codec),
            aml_codec_item(route_.codec),
            route_.dtshd_rate ? (", dtshd_rate " + std::to_string(route_.dtshd_rate)).c_str() : "");
  if (!cfg_.dump.empty())
    MAML_LOGD(TAG, "pcm:\n%s", cfg_.dump.c_str());
  if (fake_) {
    JsonObject o;
    o.add("stream", p.stream_index).add("codec", avcodec_get_name(cp->codec_id)).add("profile", cp->profile)
        .add("format", info_.format).add("passthrough", route_.passthrough).add("device", cfg_.device)
        .add("channels", cfg_.channels).add("rate", cfg_.rate).add("sample_format", snd_pcm_format_name(cfg_.format))
        .add("source", route_.source).add("codec_enum", static_cast<int>(route_.codec))
        .add("dtshd_rate", route_.dtshd_rate);
    if (!route_.passthrough)
      o.add("channel_plan", decoder_ ? plan.describe() : std::string());
    std::string s = o.str();
    hw::fake_record("audio_route", s.substr(1, s.size() - 2));
  }

  opened_ = true;
  quit_ = false;
  report_output();
  thread_ = std::thread([this] { thread_main(); });
  return kOk;
}

void AmlAudioOut::report_output()
{
  if (!ctx_.hooks)
    return;
  std::string fmt = info_.passthrough ? info_.format + "-passthrough"
                                      : std::string(avcodec_get_name(params_.codecpar->codec_id)) + "-pcm";
  ctx_.hooks->update_output("audio_format", json_quote(fmt));
  ctx_.hooks->update_output("audio_device", json_quote(info_.device));
  ctx_.hooks->update_output("passthrough", info_.passthrough ? "true" : "false");
  ctx_.hooks->update_output("audio_rate", std::to_string(info_.rate));
  ctx_.hooks->update_output("audio_channels", std::to_string(info_.channels));
  ctx_.hooks->update_output("underruns", std::to_string(info_.underruns));
}

// ---------------------------------------------------------------- feeder side

void AmlAudioOut::anchor_locked(int64_t pts, int64_t threshold_us)
{
  if (pts == kNoPts)
    return;
  if (anchors_.empty()) {
    anchors_.push_back({queued_total_, pts});
    return;
  }
  int64_t predicted = map_locked(static_cast<double>(queued_total_));
  int64_t d = pts - predicted;
  if (d > threshold_us || d < -threshold_us) {
    MAML_LOGI(TAG, "timestamp jump of %lld ms at %lld us: new clock anchor", static_cast<long long>(d / 1000),
              static_cast<long long>(pts));
    // Anchors stay in position order; one at the same position replaces.
    if (anchors_.back().pos == queued_total_)
      anchors_.back().pts = pts;
    else
      anchors_.push_back({queued_total_, pts});
  }
}

void AmlAudioOut::push_locked(const uint8_t *data, size_t bytes)
{
  queue_.insert(queue_.end(), data, data + bytes);
  queued_total_ += static_cast<int64_t>(bytes / frame_bytes_);
}

int AmlAudioOut::write(const Packet &packet, int timeout_ms)
{
  {
    std::unique_lock<std::mutex> l(m_);
    if (dead_)
      return MAML_ERR_DEVICE;
    if (!space_.wait_for(l, std::chrono::milliseconds(std::max(timeout_ms, 0)),
                         [&] { return queue_.size() < cap_bytes_ || quit_; }))
      return kErrAgain;
    if (quit_)
      return MAML_ERR_STATE;
  }
  int64_t pts = packet.pts_us != kNoPts ? packet.pts_us : packet.dts_us;
  conv_.clear();
  chunks_.clear();
  if (packer_) {
    int r = packer_->write(packet.pkt, conv_);
    if (r < 0) {
      if (rejected_++ < 5)
        MAML_LOGW(TAG, "spdif muxer rejected a packet at %lld us: %s", static_cast<long long>(pts), av_err2str(r));
      return MAML_ERR_INVALID;
    }
    std::lock_guard<std::mutex> l(m_);
    anchor_locked(pts, kJumpPassthroughUs);
    push_locked(conv_.data(), conv_.size() - conv_.size() % frame_bytes_);
  } else {
    int r = decoder_->decode(packet.pkt, conv_, chunks_);
    if (r < 0 && rejected_++ < 5)
      MAML_LOGW(TAG, "decode error at %lld us: %s", static_cast<long long>(pts), av_err2str(r));
    std::lock_guard<std::mutex> l(m_);
    size_t off = 0;
    for (const DecodedChunk &c : chunks_) {
      anchor_locked(c.pts_us, kJumpPcmUs);
      size_t n = static_cast<size_t>(c.frames) * frame_bytes_;
      push_locked(conv_.data() + off, n);
      off += n;
    }
  }
  wake_.notify_all();
  return kOk;
}

void AmlAudioOut::write_eos()
{
  std::lock_guard<std::mutex> l(m_);
  eos_ = true;
  wake_.notify_all();
}

bool AmlAudioOut::drained()
{
  std::lock_guard<std::mutex> l(m_);
  return drained_ || dead_;
}

// ---------------------------------------------------------------- control

void AmlAudioOut::pause(bool paused)
{
  std::lock_guard<std::mutex> l(m_);
  if (!opened_ || paused == paused_)
    return;
  int64_t now = mono_us();
  if (paused) {
    // Never snd_pcm_pause: on the box the driver says it can pause, but after
    // the resume the pointer stays where it was for good (seen on the box,
    // TrueHD on surround71: no audio at the receiver, the picture waiting on the
    // clock). Drop instead, as a seek does: take back what ALSA has not
    // played yet and put it in front of the queue, so nothing is lost.
    if (started_) {
      SinkStatus st;
      long delay = 0;
      if (sink_->status(&st) == 0)
        delay = std::max(0L, st.delay);
      sink_->drop();
      size_t back = std::min(history_.size(), static_cast<size_t>(delay) * frame_bytes_);
      back -= back % frame_bytes_;
      queue_.insert(queue_.begin(), history_.end() - static_cast<std::ptrdiff_t>(back), history_.end());
      history_.clear();
      written_ -= static_cast<int64_t>(back / frame_bytes_);
      started_ = false;
      snap_played_ = static_cast<double>(written_);
      snap_mono_ = now;
      MAML_LOGD(TAG, "pause: %zu frames taken back", back / frame_bytes_);
    }
    snap_running_ = false;
    paused_ = true;
  } else {
    paused_ = false;
    wake_.notify_all();
  }
}

void AmlAudioOut::reset_counters_locked()
{
  queue_.clear();
  history_.clear();
  queued_total_ = 0;
  written_ = 0;
  anchors_.clear();
  started_ = false;
  eos_ = false;
  drained_ = false;
  have_clock_ = false;
  snap_played_ = 0;
  snap_mono_ = mono_us();
  snap_running_ = false;
}

void AmlAudioOut::flush()
{
  {
    std::lock_guard<std::mutex> l(m_);
    if (!opened_)
      return;
    sink_->drop();
    reset_counters_locked();
    space_.notify_all();
  }
  if (packer_)
    packer_->reset();
  if (decoder_)
    decoder_->flush();
}

void AmlAudioOut::close()
{
  {
    std::lock_guard<std::mutex> l(m_);
    if (!opened_)
      return;
    quit_ = true;
    wake_.notify_all();
    space_.notify_all();
  }
  if (thread_.joinable())
    thread_.join();
  {
    std::lock_guard<std::mutex> l(m_);
    if (sink_)
      sink_->close();
    opened_ = false;
  }
  if (packer_)
    packer_->close();
  if (decoder_)
    decoder_->close();
  if (mixer_) {
    mixer_->restore();
    mixer_->close();
  }
  MAML_LOGI(TAG, "closed: %llu underruns", static_cast<unsigned long long>(info_.underruns));
}

AudioOutInfo AmlAudioOut::info()
{
  std::lock_guard<std::mutex> l(m_);
  return info_;
}

// ---------------------------------------------------------------- clock

int64_t AmlAudioOut::map_locked(double pos) const
{
  if (anchors_.empty())
    return kNoPts;
  const Anchor *a = &anchors_.front();
  for (const Anchor &x : anchors_) {
    if (static_cast<double>(x.pos) <= pos)
      a = &x;
    else
      break;
  }
  return a->pts + static_cast<int64_t>((pos - static_cast<double>(a->pos)) * 1e6 / cfg_.rate);
}

double AmlAudioOut::played_locked(int64_t now) const
{
  double played = snap_played_;
  if (snap_running_ && !paused_)
    played += static_cast<double>(now - snap_mono_) * cfg_.rate / 1e6;
  return std::min(played, static_cast<double>(written_));
}

bool AmlAudioOut::clock(int64_t *pts_us, int64_t *mono)
{
  std::lock_guard<std::mutex> l(m_);
  if (!have_clock_ || anchors_.empty())
    return false;
  int64_t now = mono_us();
  // Everything was played and nothing more came, as when a live source has no
  // sound: the clock would stand still, and the picture with it.
  if (!started_ && !paused_ && queue_.empty() && now - snap_mono_ > kStarvedUs)
    return false;
  double played = played_locked(now);
  if (played < 0)
    return false;
  *pts_us = map_locked(played);
  *mono = now;
  return true;
}

int64_t AmlAudioOut::delay_us()
{
  std::lock_guard<std::mutex> l(m_);
  if (!opened_ || cfg_.rate <= 0)
    return 0;
  double played = std::max(0.0, played_locked(mono_us()));
  double frames = static_cast<double>(queue_.size() / frame_bytes_) + (static_cast<double>(written_) - played);
  return static_cast<int64_t>(std::max(0.0, frames) * 1e6 / cfg_.rate);
}

// ---------------------------------------------------------------- output thread

void AmlAudioOut::snapshot_locked(const SinkStatus &st, int64_t now)
{
  bool running = st.state == SinkState::Running;
  snap_played_ = static_cast<double>(written_) - static_cast<double>(st.delay);
  snap_mono_ = now;
  snap_running_ = running;
  if ((running || st.state == SinkState::Paused) && snap_played_ >= 0)
    have_clock_ = true;
  // Anchors behind the played position are not needed any more (keep the
  // one that covers it).
  while (anchors_.size() > 1 && static_cast<double>(anchors_[1].pos) <= snap_played_)
    anchors_.pop_front();
}

void AmlAudioOut::handle_xrun_locked(const char *where)
{
  bool end = eos_ && queue_.empty();
  if (!end) {
    info_.underruns++;
    MAML_LOGW(TAG, "underrun (%s) after %lld frames, queue empty: %s", where, static_cast<long long>(written_),
              queue_.empty() ? "yes" : "no");
    if (ctx_.hooks)
      ctx_.hooks->update_output("underruns", std::to_string(info_.underruns));
  }
  sink_->prepare();
  started_ = false;
  // Everything written was played; the clock stands at the end until more
  // data plays.
  snap_played_ = static_cast<double>(written_);
  snap_mono_ = mono_us();
  snap_running_ = false;
  if (end)
    drained_ = true;
}

void AmlAudioOut::service_locked()
{
  if (dead_)
    return;
  SinkStatus st;
  if (sink_->status(&st) < 0)
    return;
  if (st.state == SinkState::Xrun) {
    handle_xrun_locked("status");
    if (sink_->status(&st) < 0)
      return;
  }
  // Move the queue into ALSA.
  std::vector<uint8_t> chunk;
  long avail = st.avail;
  while (avail > 0 && queue_.size() >= frame_bytes_) {
    long n = std::min<long>(avail, static_cast<long>(queue_.size() / frame_bytes_));
    n = std::min<long>(n, cfg_.period);
    chunk.assign(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(n * frame_bytes_));
    long w = sink_->write(chunk.data(), n);
    if (w == -EAGAIN)
      break;
    if (w == -EPIPE) {
      handle_xrun_locked("write");
      break;
    }
    if (w < 0) {
      MAML_LOGE(TAG, "pcm write: %s; audio output stops", snd_strerror(static_cast<int>(w)));
      dead_ = true;
      if (ctx_.hooks)
        ctx_.hooks->on_error(MAML_ERR_DEVICE, std::string("audio device write failed: ") + snd_strerror(static_cast<int>(w)), true);
      return;
    }
    size_t bytes = static_cast<size_t>(w) * frame_bytes_;
    history_.insert(history_.end(), queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(bytes));
    if (history_.size() > history_cap_)
      history_.erase(history_.begin(), history_.begin() + static_cast<std::ptrdiff_t>(history_.size() - history_cap_));
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(bytes));
    written_ += w;
    avail -= w;
  }
  if (queue_.size() < cap_bytes_)
    space_.notify_all();
  if (sink_->status(&st) < 0)
    return;
  int64_t now = mono_us();
  // Explicit start (start_threshold is the boundary): with half a buffer,
  // or with whatever is left at the end of the stream.
  if (!started_ && !paused_) {
    long in_alsa = cfg_.buffer - st.avail;
    bool enough = in_alsa >= cfg_.buffer / 2 || (eos_ && queue_.empty() && in_alsa > 0);
    if (enough && st.state == SinkState::Prepared) {
      int r = sink_->start();
      if (r < 0) {
        MAML_LOGW(TAG, "pcm start: %s", snd_strerror(r));
      } else {
        started_ = true;
        sink_->status(&st);
      }
    }
  }
  if (started_)
    snapshot_locked(st, now);
  if (eos_ && queue_.empty() && !drained_) {
    if (written_ == 0 || (started_ && st.delay <= 0) || st.state == SinkState::Xrun)
      drained_ = true;
  }
}

void AmlAudioOut::thread_main()
{
  pthread_setname_np(pthread_self(), "maml-aout");
  std::unique_lock<std::mutex> l(m_);
  while (!quit_) {
    service_locked();
    wake_.wait_for(l, std::chrono::milliseconds(kTickMs));
  }
}

}  // namespace

std::unique_ptr<AudioOut> create_audio_out()
{
  return std::make_unique<AmlAudioOut>();
}

}  // namespace maml
