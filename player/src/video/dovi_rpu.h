// SPDX-License-Identifier: GPL-2.0-or-later
//
// Just enough of a Dolby Vision RPU parser to tell a full enhancement layer
// (FEL) from a minimal one (MEL), as Kodi does with libdovi on the first
// RPU of a Profile 4/7 title (CoreELEC Kodi aml-5.15.196-22.0 @ 7f0e2c6a,
// BitstreamConverter.cpp processDoviRpu :2177-2224: el_type "FEL" with
// profile 4 or 7 sets doviIsFEL).
//
// The syntax follows FFmpeg's libavcodec/dovi_rpudec.c (LGPL-2.1-or-later),
// re-implemented here: rpu_data_header, the reshaping curves (polynomial and
// MMR coefficients) and the NLQ parameters of the first RPU. The MEL rule is
// libdovi's (quietvoid/dovi_tool, MIT): a Profile 7 RPU whose NLQ
// parameters are, for all three components, nlq_offset 0, vdr_in_max 1.0,
// linear_deadzone_slope 0 and linear_deadzone_threshold 0 is MEL (the
// enhancement layer adds nothing); any other NLQ is FEL.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace maml {

enum class DoviElType { None, Mel, Fel, Unknown };
const char *dovi_el_type_name(DoviElType t);

struct DoviRpuInfo {
  bool valid = false;
  std::string error;           // why not valid
  int rpu_type = 0;
  int rpu_format = 0;
  int vdr_rpu_profile = 0;
  int vdr_rpu_level = 0;
  int bl_bit_depth = 0, el_bit_depth = 0, vdr_bit_depth = 0;
  bool el_spatial_resampling = false;
  bool disable_residual = false;
  bool use_prev_vdr_rpu = false;  // NLQ not in this RPU (Unknown)
  int nlq_method = -1;            // 0 linear dead zone; -1 no NLQ
  // The NLQ parameters (component 0..2), as values.
  int64_t nlq_offset[3] = {0, 0, 0};
  double vdr_in_max[3] = {0, 0, 0};
  double dz_slope[3] = {0, 0, 0};
  double dz_threshold[3] = {0, 0, 0};
  int profile_guess = 0;  // FFmpeg ff_dovi_guess_profile_hevc: 5, 7, 4, 8 or 0
  DoviElType el_type = DoviElType::None;
};

// Parses one HEVC NAL 62 (the two NAL header bytes included, emulation
// prevention bytes still in place).
DoviRpuInfo parse_dovi_rpu(const uint8_t *nal, size_t size);

}  // namespace maml
