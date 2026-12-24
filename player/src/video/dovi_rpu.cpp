// SPDX-License-Identifier: GPL-2.0-or-later
//
// RPU parser for FEL vs MEL; see dovi_rpu.h for the sources of the syntax
// and of the rule.
#include "dovi_rpu.h"

#include <cstring>

#include "bitstream.h"
#include "bitreader.h"

namespace maml {

const char *dovi_el_type_name(DoviElType t)
{
  switch (t) {
  case DoviElType::None: return "none";
  case DoviElType::Mel: return "MEL";
  case DoviElType::Fel: return "FEL";
  case DoviElType::Unknown: return "unknown";
  }
  return "?";
}

namespace {

constexpr int kCoefFixed = 0;
constexpr int kCoefFloat = 1;
constexpr int kNlqLinearDz = 0;
constexpr int kMaxPieces = 8;

struct Coef {
  int type = kCoefFixed;
  int log2_denom = 0;

  // signed coefficient: se(v) integer part + log2_denom fraction bits, or
  // an IEEE float
  bool se(BitReader &br, double *v) const
  {
    if (type == kCoefFloat) {
      uint32_t u = static_cast<uint32_t>(br.bits(32));
      float f;
      memcpy(&f, &u, 4);
      *v = f;
      return br.ok();
    }
    int64_t ip = br.se();
    uint64_t fp = br.bits(log2_denom);
    *v = static_cast<double>(ip) + static_cast<double>(fp) / static_cast<double>(1ull << log2_denom);
    return br.ok();
  }
  bool ue(BitReader &br, double *v) const
  {
    if (type == kCoefFloat) {
      uint32_t u = static_cast<uint32_t>(br.bits(32));
      float f;
      memcpy(&f, &u, 4);
      *v = f;
      return br.ok();
    }
    uint64_t ip = br.ue();
    uint64_t fp = br.bits(log2_denom);
    *v = static_cast<double>(ip) + static_cast<double>(fp) / static_cast<double>(1ull << log2_denom);
    return br.ok();
  }
};

DoviRpuInfo fail(DoviRpuInfo r, const char *why)
{
  r.valid = false;
  r.error = why;
  r.el_type = DoviElType::Unknown;
  return r;
}

}  // namespace

DoviRpuInfo parse_dovi_rpu(const uint8_t *nal, size_t size)
{
  DoviRpuInfo r;
  if (size < 4 || ((nal[0] >> 1) & 0x3f) != kHevcNalRpu)
    return fail(r, "not a NAL 62");
  Bytes rbsp = nal_to_rbsp(nal + 2, size - 2);
  if (rbsp.empty() || rbsp[0] != 25)
    return fail(r, "no RPU prefix 0x19");
  size_t n = rbsp.size();
  while (n > 1 && rbsp[n - 1] == 0)
    n--;
  BitReader br(rbsp.data() + 1, n - 1);

  r.rpu_type = static_cast<int>(br.bits(6));
  if (r.rpu_type != 2)
    return fail(r, "rpu_type is not 2");
  r.rpu_format = static_cast<int>(br.bits(11));
  r.vdr_rpu_profile = static_cast<int>(br.bits(4));
  r.vdr_rpu_level = static_cast<int>(br.bits(4));
  if (!br.bit())
    return fail(r, "no vdr_seq_info");
  br.bit();  // chroma_resampling_explicit_filter_flag
  Coef coef;
  coef.type = static_cast<int>(br.bits(2));
  if (coef.type > kCoefFloat)
    return fail(r, "bad coefficient_data_type");
  if (coef.type == kCoefFixed) {
    coef.log2_denom = static_cast<int>(br.ue());
    if (coef.log2_denom < 13 || coef.log2_denom > 32)
      return fail(r, "bad coefficient_log2_denom");
  } else {
    coef.log2_denom = 32;
  }
  br.bits(2);  // vdr_rpu_normalized_idc
  bool bl_full_range = br.bit();
  if ((r.rpu_format & 0x700) != 0)
    return fail(r, "unsupported rpu_format");
  r.bl_bit_depth = static_cast<int>(br.ue()) + 8;
  r.el_bit_depth = static_cast<int>(br.ue() & 0xff) + 8;  // ext_mapping_idc in the upper bits
  r.vdr_bit_depth = static_cast<int>(br.ue()) + 8;
  if (r.bl_bit_depth > 16 || r.el_bit_depth > 16 || r.vdr_bit_depth > 16)
    return fail(r, "bad bit depth");
  br.bit();     // spatial_resampling_filter_flag
  br.bits(3);   // reserved_zero_3bits (dm compression)
  r.el_spatial_resampling = br.bit();
  r.disable_residual = br.bit();
  br.bit();  // vdr_dm_metadata_present_flag
  r.use_prev_vdr_rpu = br.bit();
  if (!br.ok())
    return fail(r, "truncated header");

  // FFmpeg ff_dovi_guess_profile_hevc
  if (r.vdr_rpu_profile == 0 && bl_full_range)
    r.profile_guess = 5;
  else if (r.vdr_rpu_profile == 1)
    r.profile_guess = (r.el_spatial_resampling && !r.disable_residual) ? (r.vdr_bit_depth == 12 ? 7 : 4) : 8;

  bool use_nlq = !r.disable_residual;
  if (!use_nlq) {
    r.valid = true;
    r.el_type = DoviElType::None;
    return r;
  }
  if (r.use_prev_vdr_rpu) {
    r.valid = true;
    r.el_type = DoviElType::Unknown;  // the mapping is in an earlier RPU
    return r;
  }

  br.ue();  // vdr_rpu_id
  br.ue();  // mapping_color_space
  br.ue();  // mapping_chroma_format_idc
  int pivots[3];
  for (int c = 0; c < 3; c++) {
    uint64_t np = br.ue() + 2;
    if (np > kMaxPieces + 1 || !br.ok())
      return fail(r, "bad num_pivots");
    pivots[c] = static_cast<int>(np);
    for (int i = 0; i < pivots[c]; i++)
      br.bits(r.bl_bit_depth);
  }
  r.nlq_method = static_cast<int>(br.bits(3));
  br.bits(r.bl_bit_depth);  // nlq_pred_pivot_value[0]
  br.bits(r.bl_bit_depth);  // nlq_pred_pivot_value[1]
  if (r.nlq_method != kNlqLinearDz)
    return fail(r, "unknown nlq_method_idc");
  br.ue();  // num_x_partitions_minus1
  br.ue();  // num_y_partitions_minus1

  for (int c = 0; c < 3; c++) {
    for (int i = 0; i < pivots[c] - 1; i++) {
      uint64_t mapping_idc = br.ue();
      double v;
      if (mapping_idc == 0) {  // polynomial
        uint64_t order_minus1 = br.ue();
        if (order_minus1 > 1)
          return fail(r, "bad poly_order");
        if (order_minus1 == 0 && br.bit())
          return fail(r, "linear_interp_flag not supported");
        for (uint64_t k = 0; k <= order_minus1 + 1; k++)
          coef.se(br, &v);
      } else if (mapping_idc == 1) {  // MMR
        uint64_t order_minus1 = br.bits(2);
        if (order_minus1 > 2)
          return fail(r, "bad mmr_order");
        coef.se(br, &v);  // mmr_constant
        for (uint64_t j = 0; j <= order_minus1; j++)
          for (int k = 0; k < 7; k++)
            coef.se(br, &v);
      } else {
        return fail(r, "bad mapping_idc");
      }
      if (!br.ok())
        return fail(r, "truncated mapping");
    }
  }

  for (int c = 0; c < 3; c++) {
    r.nlq_offset[c] = static_cast<int64_t>(br.bits(r.el_bit_depth));
    coef.ue(br, &r.vdr_in_max[c]);
    coef.ue(br, &r.dz_slope[c]);
    coef.ue(br, &r.dz_threshold[c]);
  }
  if (!br.ok())
    return fail(r, "truncated NLQ");

  bool mel = true;
  for (int c = 0; c < 3; c++)
    mel = mel && r.nlq_offset[c] == 0 && r.vdr_in_max[c] == 1.0 && r.dz_slope[c] == 0 && r.dz_threshold[c] == 0;
  r.el_type = mel ? DoviElType::Mel : DoviElType::Fel;
  r.valid = true;
  return r;
}

}  // namespace maml
