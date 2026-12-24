// SPDX-License-Identifier: GPL-2.0-or-later
//
// PcmSink on ALSA. hw/sw parameters as an earlier test program (pcm3p 8 ch
// 192 kHz period 9600 buffer 32768, pcm0p 2 ch 192 kHz period 9600 buffer
// 38400, 0 underruns) and Kodi's AESinkALSA (reference d.4, GPL-2.0-or-later
// notice in audio_route.h).
#include <cerrno>
#include <climits>

#include "log.h"
#include "pcm_sink.h"

namespace maml {
namespace audio {
namespace {

const char *TAG = "audio";

SinkState map_state(snd_pcm_state_t s)
{
  switch (s) {
  case SND_PCM_STATE_OPEN: return SinkState::Open;
  case SND_PCM_STATE_SETUP: return SinkState::Setup;
  case SND_PCM_STATE_PREPARED: return SinkState::Prepared;
  case SND_PCM_STATE_RUNNING: return SinkState::Running;
  case SND_PCM_STATE_PAUSED: return SinkState::Paused;
  case SND_PCM_STATE_XRUN: return SinkState::Xrun;
  default: return SinkState::Other;
  }
}

class AlsaSink final : public PcmSink {
 public:
  ~AlsaSink() override { close(); }

  int open(const std::string &device) override
  {
    const int mode = SND_PCM_NONBLOCK | SND_PCM_NO_AUTO_RESAMPLE | SND_PCM_NO_AUTO_CHANNELS | SND_PCM_NO_AUTO_FORMAT;
    int r = snd_pcm_open(&pcm_, device.c_str(), SND_PCM_STREAM_PLAYBACK, mode);
    if (r < 0) {
      pcm_ = nullptr;
      return r;
    }
    name_ = device;
    return 0;
  }

  std::vector<std::vector<int>> chmaps() override
  {
    std::vector<std::vector<int>> out;
    if (!pcm_)
      return out;
    snd_pcm_chmap_query_t **maps = snd_pcm_query_chmaps(pcm_);
    if (!maps)
      return out;
    for (int i = 0; maps[i]; i++) {
      std::vector<int> m;
      for (unsigned c = 0; c < maps[i]->map.channels; c++)
        m.push_back(static_cast<int>(maps[i]->map.pos[c]));
      out.push_back(m);
    }
    snd_pcm_free_chmaps(maps);
    return out;
  }

  int configure(const SinkRequest &req, SinkConfig *got) override
  {
    if (!pcm_)
      return -EBADF;
    snd_pcm_hw_params_t *hw;
    snd_pcm_hw_params_alloca(&hw);
    int r = snd_pcm_hw_params_any(pcm_, hw);
    if (r < 0)
      return r;
    snd_pcm_hw_params_set_access(pcm_, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_format_t fmt = SND_PCM_FORMAT_UNKNOWN;
    for (snd_pcm_format_t f : req.formats) {
      if (snd_pcm_hw_params_test_format(pcm_, hw, f) == 0) {
        fmt = f;
        break;
      }
    }
    if (fmt == SND_PCM_FORMAT_UNKNOWN) {
      MAML_LOGW(TAG, "alsa %s: none of the asked sample formats is supported", name_.c_str());
      return -EINVAL;
    }
    snd_pcm_hw_params_set_format(pcm_, hw, fmt);
    if ((r = snd_pcm_hw_params_set_channels(pcm_, hw, static_cast<unsigned>(req.channels))) < 0) {
      MAML_LOGW(TAG, "alsa %s: %d channels refused: %s", name_.c_str(), req.channels, snd_strerror(r));
      return r;
    }
    unsigned rate = static_cast<unsigned>(req.rate);
    if (req.exact_rate)
      r = snd_pcm_hw_params_set_rate(pcm_, hw, rate, 0);
    else
      r = snd_pcm_hw_params_set_rate_near(pcm_, hw, &rate, nullptr);
    if (r < 0) {
      MAML_LOGW(TAG, "alsa %s: rate %d refused: %s", name_.c_str(), req.rate, snd_strerror(r));
      return r;
    }
    snd_pcm_uframes_t period = static_cast<snd_pcm_uframes_t>(static_cast<int64_t>(rate) * req.period_us / 1000000);
    snd_pcm_uframes_t buffer = static_cast<snd_pcm_uframes_t>(static_cast<int64_t>(rate) * req.buffer_us / 1000000);
    snd_pcm_hw_params_set_period_size_near(pcm_, hw, &period, nullptr);
    snd_pcm_hw_params_set_buffer_size_near(pcm_, hw, &buffer);
    if ((r = snd_pcm_hw_params(pcm_, hw)) < 0) {
      MAML_LOGW(TAG, "alsa %s: hw_params: %s", name_.c_str(), snd_strerror(r));
      return r;
    }
    snd_pcm_hw_params_get_period_size(hw, &period, nullptr);
    snd_pcm_hw_params_get_buffer_size(hw, &buffer);
    snd_pcm_hw_params_get_rate(hw, &rate, nullptr);
    bool can_pause = snd_pcm_hw_params_can_pause(hw) != 0;

    snd_pcm_sw_params_t *sw;
    snd_pcm_sw_params_alloca(&sw);
    snd_pcm_sw_params_current(pcm_, sw);
    snd_pcm_uframes_t boundary = 0;
    snd_pcm_sw_params_get_boundary(sw, &boundary);
    snd_pcm_sw_params_set_start_threshold(pcm_, sw, boundary);  // started explicitly
    snd_pcm_sw_params_set_avail_min(pcm_, sw, period);
    snd_pcm_sw_params_set_silence_threshold(pcm_, sw, 0);
    snd_pcm_sw_params_set_silence_size(pcm_, sw, boundary);
    snd_pcm_sw_params_set_tstamp_mode(pcm_, sw, SND_PCM_TSTAMP_ENABLE);
    if ((r = snd_pcm_sw_params(pcm_, sw)) < 0) {
      MAML_LOGW(TAG, "alsa %s: sw_params: %s", name_.c_str(), snd_strerror(r));
      return r;
    }
    if ((r = snd_pcm_prepare(pcm_)) < 0)
      return r;

    got->device = name_;
    got->format = fmt;
    got->channels = req.channels;
    got->rate = static_cast<int>(rate);
    got->period = static_cast<long>(period);
    got->buffer = static_cast<long>(buffer);
    got->can_pause = can_pause;
    snd_output_t *out = nullptr;
    if (snd_output_buffer_open(&out) == 0) {
      snd_pcm_dump(pcm_, out);
      char *text = nullptr;
      size_t n = snd_output_buffer_string(out, &text);
      got->dump.assign(text ? text : "", n);
      snd_output_close(out);
    }
    return 0;
  }

  long write(const void *data, long frames) override
  {
    snd_pcm_sframes_t w = snd_pcm_writei(pcm_, data, static_cast<snd_pcm_uframes_t>(frames));
    return static_cast<long>(w);
  }

  int status(SinkStatus *st) override
  {
    snd_pcm_status_t *s;
    snd_pcm_status_alloca(&s);
    int r = snd_pcm_status(pcm_, s);
    if (r < 0)
      return r;
    st->state = map_state(snd_pcm_status_get_state(s));
    st->delay = static_cast<long>(snd_pcm_status_get_delay(s));
    st->avail = static_cast<long>(snd_pcm_status_get_avail(s));
    if (st->state == SinkState::Prepared || st->state == SinkState::Paused) {
      // avail from the last hw pointer; delay of a not running stream is
      // the frames queued.
      snd_pcm_sframes_t d = 0;
      if (snd_pcm_delay(pcm_, &d) == 0)
        st->delay = static_cast<long>(d);
    }
    return 0;
  }

  int start() override { return snd_pcm_start(pcm_); }
  int pause(bool on) override { return snd_pcm_pause(pcm_, on ? 1 : 0); }

  int drop() override
  {
    int r = snd_pcm_drop(pcm_);
    int p = snd_pcm_prepare(pcm_);
    return r < 0 ? r : p;
  }

  int prepare() override { return snd_pcm_prepare(pcm_); }

  void close() override
  {
    if (pcm_) {
      snd_pcm_drop(pcm_);
      snd_pcm_close(pcm_);
    }
    pcm_ = nullptr;
  }

 private:
  snd_pcm_t *pcm_ = nullptr;
  std::string name_;
};

}  // namespace

std::unique_ptr<PcmSink> create_alsa_sink()
{
  return std::make_unique<AlsaSink>();
}

}  // namespace audio
}  // namespace maml
