// SPDX-License-Identifier: GPL-2.0-or-later
//
// PCM decode: libavcodec decodes the stream (AAC, FLAC, Opus, PCM, and the
// bitstream formats when passthrough is off), libswresample converts it to
// the sink's sample format and rate and to the plan's channel layout, and
// the samples are laid into the sink's channel slots (ChannelPlan).
#pragma once

#include <alsa/asoundlib.h>

#include <cstdint>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
}

#include "audio_route.h"

namespace maml {
namespace audio {

struct DecodedChunk {
  int64_t pts_us;  // media time of the first sample (kNoPts when unknown)
  int frames;      // sink frames appended for it
};

class PcmDecoder {
 public:
  ~PcmDecoder() { close(); }

  // Returns 0, or MAML_ERR_UNSUPPORTED when no decoder opens.
  int open(const AVCodecParameters *cp, AVRational time_base);
  // The opened sink: its channel map, sample format and rate.
  void set_output(const std::vector<int> &sink_map, snd_pcm_format_t format, int rate);
  // Decodes one packet and appends the sink frames to out, one chunk per
  // decoded frame. Returns 0 or an AVERROR (the packet is skipped).
  int decode(const AVPacket *pkt, std::vector<uint8_t> &out, std::vector<DecodedChunk> &chunks);
  // After a seek: drops the decoder's and the resampler's state.
  void flush();
  void close();

  const ChannelPlan &plan() const { return plan_; }
  const char *codec_name() const { return dec_ ? dec_->codec->name : "?"; }

 private:
  int setup_swr(const AVFrame *f);
  void emit(const AVFrame *f, std::vector<uint8_t> &out, std::vector<DecodedChunk> &chunks);

  AVCodecContext *dec_ = nullptr;
  AVFrame *frame_ = nullptr;
  SwrContext *swr_ = nullptr;
  AVRational tb_{1, 1000};
  std::vector<int> sink_map_;
  snd_pcm_format_t format_ = SND_PCM_FORMAT_S16_LE;
  int rate_ = 48000;
  ChannelPlan plan_;
  // What swr_ was set up for.
  AVChannelLayout in_layout_{};    // as planned (an unspecified order replaced by the default)
  AVChannelLayout frame_layout_{};  // as the decoder gave it, to notice a change
  int in_rate_ = 0;
  int in_fmt_ = -1;
  std::vector<uint8_t> tmp_;
};

}  // namespace audio
}  // namespace maml
