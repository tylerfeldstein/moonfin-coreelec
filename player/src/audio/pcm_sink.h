// SPDX-License-Identifier: GPL-2.0-or-later
//
// The PCM device under the audio output: ALSA on the box, or a fake that
// plays in real time in this process (MAML_FAKE_HW=1). Non-blocking: write
// returns -EAGAIN when the buffer is full. Not thread-safe; AudioOut calls it
// under its own lock.
//
// ALSA parameters follow an earlier test program and Kodi's AESinkALSA
// InitializeHW/InitializeSW: RW interleaved,
// SND_PCM_NO_AUTO_RESAMPLE | NO_AUTO_CHANNELS | NO_AUTO_FORMAT, period about
// 50 ms, buffer about 200 ms, explicit start (start_threshold = boundary),
// avail_min = period, silence filling after the data (Kodi: silence_size =
// boundary).
//
// The fake sink (fake_sink.cpp), selected with MAML_FAKE_HW=1 unless
// MAML_FAKE_ALSA=real:
//   MAML_FAKE_ALSA_DIR      every byte written goes to <dir>/alsa-<n>-<device>.raw
//   MAML_FAKE_ALSA_DELAY_MS extra delay the sink reports (an HDMI sink/AVR
//                           latency inside snd_pcm_delay); audio is heard that
//                           much after it leaves the buffer
//   MAML_FAKE_ALSA_PPM      the sink's clock against CLOCK_MONOTONIC, in ppm
//                           (an HDMI audio clock that runs fast or slow)
//   MAML_FAKE_ALSA_NO_PAUSE 1: snd_pcm_pause is not supported (otherwise it
//                           works as on the box: after a resume the stream
//                           says running and never plays another frame)
// It accepts what the box measured: hdmi: S16_LE 2 ch; surround71 S16_LE or
// S24_LE (Kodi's log: FLOAT refused, S24NE4 used), 2 to 8 ch; the box's
// TDM-B channel maps; rates 32k to 192k. Every open, hw_params, start,
// pause, drop and xrun is recorded with hw::fake_record("alsa").
#pragma once

#include <alsa/asoundlib.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace maml {
namespace audio {

struct SinkRequest {
  std::vector<snd_pcm_format_t> formats;  // in order of preference
  int channels = 2;
  int rate = 48000;
  bool exact_rate = true;
  int period_us = 50000;
  int buffer_us = 200000;
};

struct SinkConfig {
  std::string device;  // the name that opened
  snd_pcm_format_t format = SND_PCM_FORMAT_S16_LE;
  int channels = 0;
  int rate = 0;
  long period = 0;  // frames
  long buffer = 0;  // frames
  bool can_pause = false;
  std::string dump;  // snd_pcm_dump text (ALSA) or a summary (fake)
};

enum class SinkState { Open, Setup, Prepared, Running, Paused, Xrun, Other };

struct SinkStatus {
  SinkState state = SinkState::Other;
  long delay = 0;  // frames written and not yet heard (snd_pcm_status delay)
  long avail = 0;  // frames that can be written now
};

class PcmSink {
 public:
  virtual ~PcmSink() = default;
  // 0 or a negative errno.
  virtual int open(const std::string &device) = 0;
  // Channel maps the device offers (SND_CHMAP_* lists); empty when unknown.
  virtual std::vector<std::vector<int>> chmaps() = 0;
  virtual int configure(const SinkRequest &req, SinkConfig *got) = 0;
  // Frames written, -EAGAIN (full), -EPIPE (xrun) or another negative errno.
  virtual long write(const void *data, long frames) = 0;
  virtual int status(SinkStatus *st) = 0;
  virtual int start() = 0;
  // Negative when the device cannot pause (the caller then drops).
  virtual int pause(bool on) = 0;
  // snd_pcm_drop then snd_pcm_prepare: everything buffered is gone.
  virtual int drop() = 0;
  // After an xrun.
  virtual int prepare() = 0;
  virtual void close() = 0;
};

std::unique_ptr<PcmSink> create_alsa_sink();
std::unique_ptr<PcmSink> create_fake_sink();

// ---- test access to the fake sink (fake_sink.cpp)

// When the sample at output frame index `frame` (counted from the last
// prepare of the most recently opened fake sink) is heard, in mono_us; false
// if it has not been scheduled yet (not written or the sink not running).
bool fake_sink_heard_at(int64_t frame, int64_t *mono_us);
// The fake sink stops taking samples for ms (an HDMI re-train after a mode
// switch): the samples after it are heard that much later.
void fake_sink_stall(int ms);
// Number of fake sinks opened in this process.
int fake_sink_count();

}  // namespace audio
}  // namespace maml
