// SPDX-License-Identifier: GPL-2.0-or-later
//
// The HEVC SPS up to its VUI colour description (ITU-T H.265 7.3.2.2 and
// E.2.1), so the player can tell HDR10 (transfer 16, PQ), HLG (18) and SDR
// apart when the container has no Colour element. Header-only demux reports
// what the container says (seen in real files); the SPS is what the decoder
// sees.
#pragma once

#include <cstddef>
#include <cstdint>

extern "C" {
#include <libavutil/rational.h>
}

namespace maml {

struct HevcSpsInfo {
  bool valid = false;
  int width = 0, height = 0;  // before the conformance window
  int bit_depth = 8;
  bool vui = false;
  bool colour_description = false;
  int colour_primaries = 2, transfer = 2, matrix = 2;  // 2 = unspecified
  bool full_range = false;
  AVRational sar{0, 1};
};

// nal: one SPS NAL unit (type 33) with its 2-byte header, emulation
// prevention bytes in place.
HevcSpsInfo parse_hevc_sps(const uint8_t *nal, size_t size);

}  // namespace maml
