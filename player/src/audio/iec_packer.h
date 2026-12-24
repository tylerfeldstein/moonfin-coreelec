// SPDX-License-Identifier: GPL-2.0-or-later
//
// IEC 61937 packing with libavformat's spdif muxer (as an earlier test program,
// proven on the box for TrueHD/MAT, DTS-HD MA and E-AC-3). The muxer writes into
// memory; each write() returns the bursts it completed. TrueHD is gathered
// into 61440-byte MAT frames (24 access units, 20 ms at 48 kHz), E-AC-3
// into 24576-byte bursts, DTS-HD as type IV bursts at dtshd_rate.
#pragma once

#include <cstdint>
#include <vector>

extern "C" {
#include <libavcodec/codec_par.h>
#include <libavcodec/packet.h>
#include <libavformat/avformat.h>
}

namespace maml {
namespace audio {

class IecPacker {
 public:
  ~IecPacker() { close(); }

  // dtshd_rate: 0, 192000 (HRA) or 768000 (MA); dtshd_fallback_time is set
  // to -1 with it, as on the box. Returns 0 or an AVERROR.
  int open(const AVCodecParameters *cp, AVRational time_base, int dtshd_rate);
  // Packs one packet; the bytes of every burst completed by it are appended
  // to out (S16 little-endian words, 2 or 8 channels interleaved as the
  // device takes them). Returns 0 or an AVERROR (packet rejected).
  int write(const AVPacket *pkt, std::vector<uint8_t> &out);
  // Forgets every partial burst (after a seek): the muxer is opened again.
  int reset();
  void close();

 private:
  static int on_write(void *opaque, const uint8_t *buf, int size);
  AVFormatContext *mux_ = nullptr;
  AVCodecParameters *par_ = nullptr;
  AVRational tb_{1, 1000};
  int dtshd_rate_ = 0;
  std::vector<uint8_t> *out_ = nullptr;
  AVPacket *tmp_ = nullptr;
};

}  // namespace audio
}  // namespace maml
