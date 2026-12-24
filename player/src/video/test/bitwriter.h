// SPDX-License-Identifier: GPL-2.0-or-later
//
// A big-endian bit writer with Exp-Golomb codes, and a generator of Dolby
// Vision RPUs with the syntax of FFmpeg's dovi_rpudec.c, for the tests. The
// box's titles cannot be read from the build container, so the RPUs of a
// Profile 7 FEL, a Profile 7 MEL, a Profile 8.1 and a Profile 5 title are
// written here field by field.
#pragma once

#include <cstdint>
#include <vector>

#include "bitstream.h"

namespace test {

class BitWriter {
 public:
  void bit(bool b)
  {
    if (n_ % 8 == 0)
      d_.push_back(0);
    if (b)
      d_.back() |= static_cast<uint8_t>(0x80 >> (n_ % 8));
    n_++;
  }
  void bits(uint64_t v, int count)
  {
    for (int i = count - 1; i >= 0; i--)
      bit((v >> i) & 1);
  }
  void ue(uint64_t v)
  {
    uint64_t x = v + 1;
    int len = 0;
    while ((x >> len) > 1)
      len++;
    bits(0, len);
    bits(x, len + 1);
  }
  void se(int64_t v) { ue(v > 0 ? static_cast<uint64_t>(2 * v - 1) : static_cast<uint64_t>(-2 * v)); }
  void align()
  {
    while (n_ % 8)
      bit(false);
  }
  const std::vector<uint8_t> &data() const { return d_; }

 private:
  std::vector<uint8_t> d_;
  size_t n_ = 0;
};

struct RpuSpec {
  int vdr_rpu_profile = 1;  // 0 for Profile 5, 1 otherwise
  bool bl_full_range = false;
  int bl_depth = 10, el_depth = 10, vdr_depth = 12;
  bool el_spatial_resampling = true;
  bool disable_residual = false;
  // NLQ per component (fixed point, log2_denom 23)
  uint64_t nlq_offset[3] = {0, 0, 0};
  uint64_t vdr_in_max_int[3] = {1, 1, 1};
  uint64_t vdr_in_max_frac[3] = {0, 0, 0};
  uint64_t slope_frac[3] = {0, 0, 0};
  uint64_t threshold_frac[3] = {0, 0, 0};
};

// A Profile 7 FEL RPU's NLQ as dovi_tool shows real FEL titles: offsets
// around the EL's mid level, vdr_in_max below 1, a dead zone.
inline RpuSpec rpu_p7_fel()
{
  RpuSpec s;
  for (int c = 0; c < 3; c++) {
    s.nlq_offset[c] = 512;
    s.vdr_in_max_int[c] = 0;
    s.vdr_in_max_frac[c] = 0x3fffff;
    s.slope_frac[c] = 0x10000;
    s.threshold_frac[c] = 0x400;
  }
  return s;
}
// MEL: the EL adds nothing (libdovi's rule).
inline RpuSpec rpu_p7_mel() { return RpuSpec(); }
inline RpuSpec rpu_p81()
{
  RpuSpec s;
  s.el_spatial_resampling = false;
  s.disable_residual = true;
  s.vdr_depth = 12;
  return s;
}
inline RpuSpec rpu_p5()
{
  RpuSpec s;
  s.vdr_rpu_profile = 0;
  s.bl_full_range = true;
  s.el_spatial_resampling = false;
  s.disable_residual = true;
  return s;
}

// CRC-32/MPEG-2: polynomial 0x04C11DB7, initial value 0xFFFFFFFF, MSB
// first, no final XOR.
inline uint32_t crc32_mpeg2(const uint8_t *d, size_t n)
{
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    crc ^= static_cast<uint32_t>(d[i]) << 24;
    for (int b = 0; b < 8; b++)
      crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
  }
  return crc;
}

// The whole NAL 62: header bytes, emulation prevention, trailing 0x80.
inline maml::Bytes make_rpu_nal(const RpuSpec &s)
{
  const int denom = 23;
  BitWriter w;
  w.bits(0x19, 8);
  w.bits(2, 6);    // rpu_type
  w.bits(0, 11);   // rpu_format
  w.bits(s.vdr_rpu_profile, 4);
  w.bits(0, 4);    // vdr_rpu_level
  w.bit(true);     // vdr_seq_info_present
  w.bit(false);    // chroma_resampling_explicit_filter
  w.bits(0, 2);    // coefficient_data_type: fixed
  w.ue(denom);
  w.bits(1, 2);    // vdr_rpu_normalized_idc
  w.bit(s.bl_full_range);
  w.ue(s.bl_depth - 8);
  w.ue(s.el_depth - 8);
  w.ue(s.vdr_depth - 8);
  w.bit(false);    // spatial_resampling_filter
  w.bits(0, 3);
  w.bit(s.el_spatial_resampling);
  w.bit(s.disable_residual);
  w.bit(false);    // vdr_dm_metadata_present: no DM metadata (FFmpeg then uses defaults)
  w.bit(false);    // use_prev_vdr_rpu
  w.ue(0);         // vdr_rpu_id
  w.ue(0);         // mapping_color_space
  w.ue(0);         // mapping_chroma_format_idc
  for (int c = 0; c < 3; c++) {
    w.ue(0);  // num_pivots_minus2: one piece
    w.bits(0, s.bl_depth);
    w.bits((1u << s.bl_depth) - 1, s.bl_depth);
  }
  if (!s.disable_residual) {
    w.bits(0, 3);  // nlq_method_idc: linear dead zone
    w.bits(0, s.bl_depth);
    w.bits((1u << s.bl_depth) - 1, s.bl_depth);
  }
  w.ue(0);  // num_x_partitions_minus1
  w.ue(0);  // num_y_partitions_minus1
  // luma: a linear polynomial; chroma: first order MMR
  w.ue(0);
  w.ue(0);
  w.bit(false);  // linear_interp_flag
  w.se(0);
  w.bits(0, denom);
  w.se(1);
  w.bits(0, denom);
  for (int c = 1; c < 3; c++) {
    w.ue(1);
    w.bits(0, 2);  // mmr_order_minus1
    w.se(0);
    w.bits(0x400000, denom);  // constant 0.5
    for (int k = 0; k < 7; k++) {
      w.se(k == 0 ? 1 : 0);
      w.bits(0, denom);
    }
  }
  if (!s.disable_residual) {
    for (int c = 0; c < 3; c++) {
      w.bits(s.nlq_offset[c], s.el_depth);
      w.ue(s.vdr_in_max_int[c]);
      w.bits(s.vdr_in_max_frac[c], denom);
      w.ue(0);
      w.bits(s.slope_frac[c], denom);
      w.ue(0);
      w.bits(s.threshold_frac[c], denom);
    }
  }
  // rpu_alignment_zero_bits, then rpu_data_crc32: CRC-32/MPEG-2 over the
  // RPU after its 0x19 prefix (what FFmpeg's ff_dovi_rpu_parse and
  // dovi_tool check), then the 0x80 terminator. The player's parser reads
  // neither; FFmpeg's decoder accepts the RPU only with them.
  w.align();
  maml::Bytes rbsp = w.data();
  uint32_t crc = crc32_mpeg2(rbsp.data() + 1, rbsp.size() - 1);
  for (int i = 3; i >= 0; i--)
    rbsp.push_back(static_cast<uint8_t>(crc >> (8 * i)));
  rbsp.push_back(0x80);
  maml::Bytes nal = {static_cast<uint8_t>(62 << 1), 0x01};
  maml::Bytes ep = maml::rbsp_to_nal(rbsp.data(), rbsp.size());
  nal.insert(nal.end(), ep.begin(), ep.end());
  return nal;
}

}  // namespace test
