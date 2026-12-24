// SPDX-License-Identifier: GPL-2.0-or-later
//
// HEVC SPS parser up to the VUI colour description (ITU-T H.265 7.3.2.2,
// 7.3.3 profile_tier_level, 7.3.4 scaling_list_data, 7.3.7 st_ref_pic_set,
// E.2.1 vui_parameters).
#include "hevc_sps.h"

#include <algorithm>

#include "bitreader.h"
#include "bitstream.h"

namespace maml {

namespace {

void skip_profile_tier_level(BitReader &br, int max_sub_layers_minus1)
{
  br.skip(88);  // general profile space .. general_inbld/reserved
  br.skip(8);   // general_level_idc
  bool prof[8] = {false}, lvl[8] = {false};
  for (int i = 0; i < max_sub_layers_minus1; i++) {
    prof[i] = br.bit();
    lvl[i] = br.bit();
  }
  if (max_sub_layers_minus1 > 0)
    for (int i = max_sub_layers_minus1; i < 8; i++)
      br.skip(2);
  for (int i = 0; i < max_sub_layers_minus1; i++) {
    if (prof[i])
      br.skip(88);
    if (lvl[i])
      br.skip(8);
  }
}

void skip_scaling_list_data(BitReader &br)
{
  for (int size_id = 0; size_id < 4; size_id++) {
    for (int matrix_id = 0; matrix_id < 6; matrix_id += (size_id == 3) ? 3 : 1) {
      if (!br.bit()) {
        br.ue();  // scaling_list_pred_matrix_id_delta
      } else {
        int coef_num = std::min(64, 1 << (4 + (size_id << 1)));
        if (size_id > 1)
          br.se();  // scaling_list_dc_coef_minus8
        for (int i = 0; i < coef_num && br.ok(); i++)
          br.se();
      }
    }
  }
}

}  // namespace

HevcSpsInfo parse_hevc_sps(const uint8_t *nal, size_t size)
{
  HevcSpsInfo s;
  if (size < 4 || hevc_nal_type(nal) != 33)
    return s;
  Bytes rbsp = nal_to_rbsp(nal + 2, size - 2);
  BitReader br(rbsp.data(), rbsp.size());
  br.skip(4);  // sps_video_parameter_set_id
  int max_sub_layers_minus1 = static_cast<int>(br.bits(3));
  br.skip(1);  // temporal_id_nesting
  skip_profile_tier_level(br, max_sub_layers_minus1);
  br.ue();  // sps_seq_parameter_set_id
  uint64_t chroma = br.ue();
  if (chroma == 3)
    br.skip(1);
  s.width = static_cast<int>(br.ue());
  s.height = static_cast<int>(br.ue());
  if (br.bit())
    for (int i = 0; i < 4; i++)
      br.ue();
  s.bit_depth = static_cast<int>(br.ue()) + 8;
  br.ue();  // bit_depth_chroma_minus8
  int log2_max_poc_lsb = static_cast<int>(br.ue()) + 4;
  bool ordering = br.bit();
  for (int i = ordering ? 0 : max_sub_layers_minus1; i <= max_sub_layers_minus1; i++) {
    br.ue();
    br.ue();
    br.ue();
  }
  for (int i = 0; i < 6; i++)
    br.ue();  // coding/transform block sizes and hierarchy depths
  if (br.bit() && br.bit())  // scaling_list_enabled, sps_scaling_list_data_present
    skip_scaling_list_data(br);
  br.skip(2);  // amp, sample_adaptive_offset
  if (br.bit()) {  // pcm_enabled
    br.skip(8);
    br.ue();
    br.ue();
    br.skip(1);
  }
  uint64_t num_st = br.ue();
  if (num_st > 64 || !br.ok())
    return s;
  int num_delta_pocs[65] = {0};
  for (uint64_t idx = 0; idx < num_st && br.ok(); idx++) {
    bool inter = idx != 0 && br.bit();
    if (inter) {
      br.skip(1);  // delta_rps_sign
      br.ue();     // abs_delta_rps_minus1
      int ref = static_cast<int>(idx) - 1;
      int count = 0;
      for (int j = 0; j <= num_delta_pocs[ref]; j++) {
        bool used = br.bit();
        bool use_delta = used ? true : br.bit();
        if (used || use_delta)
          count++;
      }
      num_delta_pocs[idx] = count;
    } else {
      uint64_t neg = br.ue(), pos = br.ue();
      if (neg > 16 || pos > 16)
        return s;
      for (uint64_t i = 0; i < neg + pos; i++) {
        br.ue();
        br.skip(1);
      }
      num_delta_pocs[idx] = static_cast<int>(neg + pos);
    }
  }
  if (br.bit()) {  // long_term_ref_pics_present
    uint64_t n = br.ue();
    for (uint64_t i = 0; i < n && br.ok(); i++) {
      br.skip(static_cast<size_t>(log2_max_poc_lsb));
      br.skip(1);
    }
  }
  br.skip(2);  // temporal_mvp, strong_intra_smoothing
  if (!br.ok())
    return s;
  s.valid = true;
  s.vui = br.bit();
  if (!s.vui)
    return s;
  if (br.bit()) {  // aspect_ratio_info_present
    static const AVRational kSar[17] = {{0, 1},   {1, 1},   {12, 11}, {10, 11}, {16, 11}, {40, 33},
                                        {24, 11}, {20, 11}, {32, 11}, {80, 33}, {18, 11}, {15, 11},
                                        {64, 33}, {160, 99}, {4, 3},  {3, 2},   {2, 1}};
    int idc = static_cast<int>(br.bits(8));
    if (idc == 255) {
      int w = static_cast<int>(br.bits(16)), h = static_cast<int>(br.bits(16));
      s.sar = AVRational{w, h};
    } else if (idc < 17) {
      s.sar = kSar[idc];
    }
  }
  if (br.bit())  // overscan_info_present
    br.skip(1);
  if (br.bit()) {  // video_signal_type_present
    br.skip(3);
    s.full_range = br.bit();
    if (br.bit()) {
      s.colour_description = true;
      s.colour_primaries = static_cast<int>(br.bits(8));
      s.transfer = static_cast<int>(br.bits(8));
      s.matrix = static_cast<int>(br.bits(8));
    }
  }
  if (!br.ok())
    s.valid = false;
  return s;
}

}  // namespace maml
