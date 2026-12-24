// SPDX-License-Identifier: GPL-2.0-or-later
//
// The audio output: passthrough as IEC 61937 (libavformat's spdif muxer) or
// PCM decode, the ALSA device and mixer routing, and the audio clock.
// Implemented in src/audio. The working code is an earlier test program;
// the reference is CoreELEC's Kodi, branch aml-5.15.196-22.0 (TrueHD and
// DTS-HD MA on surround71 / TDM-B 8 ch 192 kHz, the rest on hdmi: / SPDIF-B,
// mixer routing written before every open, LPCM Playback Volume 255).
//
// Calls from the core follow the same rule as VideoOut: never two at the
// same time on one AudioOut (write/write_eos from the audio feeder thread,
// the rest from the control thread). clock(), delay_us(), drained() and
// info() may be called from any thread at any time (AvSync reads the clock
// from the video pacing thread).
//
// Life cycle: create_audio_out -> open -> { write* | write_eos | flush |
// pause }* -> close -> destroy. A track switch closes this object and opens
// a new one.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "common.h"
#include "hooks.h"
#include "media_types.h"

namespace maml {

struct AudioOutInfo {
  std::string format;  // what goes to the sink: "truehd", "eac3", "dtshd-ma", "pcm", ...
  bool passthrough = false;
  std::string device;  // ALSA device name
  int rate = 0;        // ALSA rate
  int channels = 0;    // ALSA channels
  uint64_t underruns = 0;
};

class AudioOut {
 public:
  virtual ~AudioOut() = default;

  // Chooses passthrough (params.passthrough says what the sink takes) or
  // PCM, writes the mixer routing, opens the PCM. Starts paused: write()
  // fills the buffer, nothing is heard until pause(false). Returns kOk,
  // MAML_ERR_UNSUPPORTED or MAML_ERR_DEVICE (the core then plays without
  // audio and reports a recoverable error).
  virtual int open(const AudioParams &params, const ModuleContext &ctx) = 0;

  // Takes one packet. Returns kOk when consumed, kErrAgain when the buffer
  // is full and timeout_ms passed (the core offers it again), or a
  // MAML_ERR_* (reported, packet dropped). Returns within timeout_ms.
  virtual int write(const Packet &packet, int timeout_ms) = 0;

  // No more packets until the next flush; play out what is buffered.
  virtual void write_eos() = 0;
  // True after write_eos once everything buffered was played. Thread-safe.
  virtual bool drained() = 0;

  // Pause or resume output. While paused, the clock stands still.
  virtual void pause(bool paused) = 0;

  // Drops everything buffered (snd_pcm_drop and the muxer's state). The
  // clock is invalid until the first sample after the flush plays. Paused
  // state is kept.
  virtual void flush() = 0;

  // The audio clock: *pts_us is the media time of the sample at the DAC at
  // CLOCK_MONOTONIC time *mono_us (pts of the sample being written minus
  // snd_pcm_delay). Returns false while no sample has played since open or
  // flush. While paused it returns the paused position with the current
  // mono time. Thread-safe. Does not include the user audio delay: AvSync
  // applies that.
  virtual bool clock(int64_t *pts_us, int64_t *mono_us) = 0;

  // Time written to ALSA (and to the muxer) that is not audible yet.
  virtual int64_t delay_us() = 0;

  // Closes the PCM and puts back every mixer value it changed.
  virtual void close() = 0;

  virtual AudioOutInfo info() = 0;
};

// Defined by the implementation in src/audio.
std::unique_ptr<AudioOut> create_audio_out();

}  // namespace maml
