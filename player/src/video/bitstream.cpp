// SPDX-License-Identifier: GPL-2.0-or-later
//
// Bitstream conversion for the Amlogic decoder; see bitstream.h. Ported
// from an earlier test program and CoreELEC Kodi aml-5.15.196-22.0 @ 7f0e2c6a
// (xbmc/utils/BitstreamConverter.cpp, xbmc/cores/VideoPlayer/DVDCodecs/
// Video/AMLCodec.cpp), Copyright (C) 2005-2018 Team Kodi, https://kodi.tv.
//
// This program is free software; you can redistribute it and/or modify it
// under the terms of the GNU General Public License as published by the Free
// Software Foundation; either version 2 of the License, or (at your option)
// any later version.
#include "bitstream.h"

#include <cstring>

namespace maml {

namespace {

const uint8_t kSc4[4] = {0, 0, 0, 1};
const uint8_t kSc3[3] = {0, 0, 1};

void put(Bytes *out, const uint8_t *p, size_t n) { out->insert(out->end(), p, p + n); }

bool is_annexb(const uint8_t *p, size_t size)
{
  return size >= 4 && p[0] == 0 && p[1] == 0 && (p[2] == 1 || (p[2] == 0 && p[3] == 1));
}

}  // namespace

bool split_nals(const uint8_t *in, size_t size, int length_size, std::vector<NalRef> *out)
{
  out->clear();
  if (length_size > 0) {
    const uint8_t *p = in, *end = in + size;
    while (p + length_size <= end) {
      size_t len = 0;
      for (int i = 0; i < length_size; i++)
        len = (len << 8) | p[i];
      p += length_size;
      if (len == 0)
        continue;
      if (len > static_cast<size_t>(end - p))
        return false;
      out->push_back({p, len});
      p += len;
    }
    return true;
  }
  // Annex B: a NAL runs from after a start code to the next start code;
  // zero bytes before that start code (trailing_zero_8bits, or the first
  // byte of a 4-byte start code) are not part of it.
  size_t i = 0;
  auto find_sc = [&](size_t from) -> size_t {
    for (size_t k = from; k + 2 < size; k++)
      if (in[k] == 0 && in[k + 1] == 0 && in[k + 2] == 1)
        return k;
    return size;
  };
  i = find_sc(0);
  while (i < size) {
    size_t start = i + 3;
    size_t next = find_sc(start);
    size_t end = next;
    while (end > start && in[end - 1] == 0)
      end--;
    if (end > start)
      out->push_back({in + start, end - start});
    i = next;
  }
  return true;
}

Bytes nal_to_rbsp(const uint8_t *nal, size_t size)
{
  Bytes r;
  r.reserve(size);
  int zeros = 0;
  for (size_t i = 0; i < size; i++) {
    if (zeros >= 2 && nal[i] == 3) {
      zeros = 0;
      continue;
    }
    r.push_back(nal[i]);
    zeros = nal[i] == 0 ? zeros + 1 : 0;
  }
  return r;
}

Bytes rbsp_to_nal(const uint8_t *rbsp, size_t size)
{
  Bytes r;
  r.reserve(size + size / 64 + 4);
  int zeros = 0;
  for (size_t i = 0; i < size; i++) {
    if (zeros >= 2 && rbsp[i] <= 3) {
      r.push_back(3);
      zeros = 0;
    }
    r.push_back(rbsp[i]);
    zeros = rbsp[i] == 0 ? zeros + 1 : 0;
  }
  return r;
}

// ---------------------------------------------------------------- HEVC

// BitstreamConverter.cpp:1113-1175.
bool hevc_extradata_to_annexb(const uint8_t *ed, size_t size, Bytes *out, int *length_size, Bytes *first_sps)
{
  out->clear();
  if (first_sps)
    first_sps->clear();
  if (!ed || size == 0)
    return false;
  if (is_annexb(ed, size)) {
    out->assign(ed, ed + size);
    *length_size = 0;
    if (first_sps) {
      std::vector<NalRef> nals;
      split_nals(ed, size, 0, &nals);
      for (const NalRef &n : nals)
        if (n.size >= 2 && hevc_nal_type(n.data) == 33 && hevc_layer_id(n.data) == 0 && first_sps->empty())
          first_sps->assign(n.data, n.data + n.size);
    }
    return true;
  }
  if (size < 23)
    return false;
  const uint8_t *p = ed + 21;
  const uint8_t *end = ed + size;
  *length_size = (*p++ & 3) + 1;
  int arrays = *p++;
  while (arrays-- > 0 && p + 3 <= end) {
    int type = *p++ & 0x3f;
    int n = (p[0] << 8) | p[1];
    p += 2;
    while (n-- > 0 && p + 2 <= end) {
      size_t len = (static_cast<size_t>(p[0]) << 8) | p[1];
      p += 2;
      if (len > static_cast<size_t>(end - p))
        return false;
      bool keep = type == 32 || type == 33 || type == 34;  // VPS, SPS, PPS
      if (keep && len >= 2 && hevc_layer_id(p) > 0)
        keep = false;
      if (keep) {
        put(out, kSc4, 4);
        put(out, p, len);
        if (type == 33 && first_sps && first_sps->empty())
          first_sps->assign(p, p + len);
      }
      p += len;
    }
  }
  return !out->empty();
}

namespace {

// SEI message walk over an RBSP (after the 2-byte NAL header).
struct SeiMsg {
  int type = 0;
  size_t start = 0;     // offset of the first payloadType byte
  size_t payload = 0;   // offset of the payload
  size_t size = 0;      // payload size
};

bool parse_sei(const Bytes &rbsp, std::vector<SeiMsg> *msgs)
{
  size_t i = 2;
  while (i < rbsp.size()) {
    // rbsp_trailing_bits: a 0x80 byte that ends the RBSP
    if (rbsp[i] == 0x80 && i + 1 == rbsp.size())
      break;
    SeiMsg m;
    m.start = i;
    int t = 0, s = 0;
    while (i < rbsp.size() && rbsp[i] == 0xff) {
      t += 255;
      i++;
    }
    if (i >= rbsp.size())
      return false;
    t += rbsp[i++];
    while (i < rbsp.size() && rbsp[i] == 0xff) {
      s += 255;
      i++;
    }
    if (i >= rbsp.size())
      return false;
    s += rbsp[i++];
    m.type = t;
    m.payload = i;
    m.size = static_cast<size_t>(s);
    if (m.payload + m.size > rbsp.size())
      return false;
    msgs->push_back(m);
    i = m.payload + m.size;
  }
  return true;
}

bool is_hdr10plus(const Bytes &rbsp, const SeiMsg &m)
{
  if (m.type != 4 || m.size < 6)
    return false;
  const uint8_t *p = rbsp.data() + m.payload;
  return p[0] == 0xb5 && p[1] == 0x00 && p[2] == 0x3c && p[3] == 0x00 && p[4] == 0x01 && p[5] == 0x04;
}

}  // namespace

bool hevc_sei_has_hdr10plus(const uint8_t *nal, size_t size)
{
  if (size < 3 || hevc_nal_type(nal) != kHevcNalSeiPrefix)
    return false;
  Bytes rbsp = nal_to_rbsp(nal, size);
  std::vector<SeiMsg> msgs;
  parse_sei(rbsp, &msgs);
  for (const SeiMsg &m : msgs)
    if (is_hdr10plus(rbsp, m))
      return true;
  return false;
}

Bytes hevc_sei_without_hdr10plus(const uint8_t *nal, size_t size)
{
  Bytes rbsp = nal_to_rbsp(nal, size);
  std::vector<SeiMsg> msgs;
  if (!parse_sei(rbsp, &msgs))
    return Bytes(nal, nal + size);
  Bytes kept(rbsp.begin(), rbsp.begin() + 2);
  int left = 0;
  for (const SeiMsg &m : msgs) {
    if (is_hdr10plus(rbsp, m))
      continue;
    kept.insert(kept.end(), rbsp.begin() + m.start, rbsp.begin() + m.payload + m.size);
    left++;
  }
  if (!left)
    return Bytes();
  kept.push_back(0x80);
  return rbsp_to_nal(kept.data(), kept.size());
}

bool hevc_au_to_annexb(const uint8_t *in, size_t size, int length_size, const HevcAuOptions &opt, Bytes *out,
                       HevcAuStats *st, Bytes *rpu)
{
  out->clear();
  std::vector<NalRef> nals;
  if (!split_nals(in, size, length_size, &nals))
    return false;
  // Plain copy when the input is Annex B and nothing is to be changed.
  bool copy = length_size == 0 && !opt.remove_dovi && !opt.remove_hdr10plus;
  out->reserve(size + nals.size() * 4);
  for (const NalRef &n : nals) {
    if (n.size < 2)
      continue;
    int type = hevc_nal_type(n.data);
    st->nals++;
    if (hevc_layer_id(n.data) > 0) {
      st->layer_dropped++;
      copy = false;
      continue;
    }
    if (type == kHevcNalRpu || type == kHevcNalEl) {
      if (type == kHevcNalRpu) {
        st->rpu++;
        if (rpu && rpu->empty())
          rpu->assign(n.data, n.data + n.size);
      } else {
        st->el++;
      }
      if (opt.remove_dovi) {
        st->dovi_removed++;
        continue;
      }
    }
    Bytes sei;
    const uint8_t *data = n.data;
    size_t len = n.size;
    if (type == kHevcNalSeiPrefix && hevc_sei_has_hdr10plus(n.data, n.size)) {
      st->hdr10plus_sei++;
      if (opt.remove_hdr10plus) {
        st->hdr10plus_removed++;
        sei = hevc_sei_without_hdr10plus(n.data, n.size);
        if (sei.empty())
          continue;
        data = sei.data();
        len = sei.size();
      }
    }
    if (out->empty() || type == kHevcNalRpu)
      put(out, kSc4, 4);
    else
      put(out, kSc3, 3);
    put(out, data, len);
  }
  if (copy)
    out->assign(in, in + size);
  return true;
}

// ---------------------------------------------------------------- H.264

bool avc_extradata_to_annexb(const uint8_t *ed, size_t size, Bytes *out, int *length_size)
{
  out->clear();
  if (!ed || size == 0)
    return false;
  if (is_annexb(ed, size)) {
    out->assign(ed, ed + size);
    *length_size = 0;
    return true;
  }
  if (size < 7 || ed[0] != 1)
    return false;
  *length_size = (ed[4] & 3) + 1;
  const uint8_t *p = ed + 5, *end = ed + size;
  for (int pass = 0; pass < 2; pass++) {
    if (p >= end)
      break;
    int n = pass == 0 ? (*p++ & 0x1f) : *p++;
    while (n-- > 0 && p + 2 <= end) {
      size_t len = (static_cast<size_t>(p[0]) << 8) | p[1];
      p += 2;
      if (len > static_cast<size_t>(end - p))
        return false;
      put(out, kSc4, 4);
      put(out, p, len);
      p += len;
    }
  }
  return !out->empty();
}

bool avc_au_to_annexb(const uint8_t *in, size_t size, int length_size, Bytes *out)
{
  out->clear();
  if (length_size == 0) {
    out->assign(in, in + size);
    return true;
  }
  std::vector<NalRef> nals;
  if (!split_nals(in, size, length_size, &nals))
    return false;
  for (const NalRef &n : nals) {
    int type = n.data[0] & 0x1f;
    if (out->empty() || type == 7 || type == 8)
      put(out, kSc4, 4);
    else
      put(out, kSc3, 3);
    put(out, n.data, n.size);
  }
  return true;
}

// ---------------------------------------------------------------- AV1

namespace {

bool read_leb128(const uint8_t *p, size_t avail, uint64_t *value, size_t *len)
{
  uint64_t v = 0;
  for (size_t i = 0; i < 8 && i < avail; i++) {
    v |= static_cast<uint64_t>(p[i] & 0x7f) << (7 * i);
    if (!(p[i] & 0x80)) {
      *value = v;
      *len = i + 1;
      return true;
    }
  }
  return false;
}

}  // namespace

// AMLCodec.cpp av1_write_obu_with_header (:1213-1247) for the
// low-overhead format: the OBU size field written as obu_size = len + 4.
bool av1_frame_to_aml(const uint8_t *in, size_t size, Bytes *out)
{
  out->clear();
  const uint8_t *p = in, *end = in + size;
  while (p < end) {
    size_t avail = static_cast<size_t>(end - p);
    uint8_t h = p[0];
    if (h & 0x80)
      return false;  // forbidden bit
    bool ext = (h & 0x04) != 0;
    bool has_size = (h & 0x02) != 0;
    size_t hdr = 1 + (ext ? 1 : 0);
    if (hdr > avail)
      return false;
    uint64_t payload = 0;
    size_t leb = 0;
    if (has_size) {
      if (!read_leb128(p + hdr, avail - hdr, &payload, &leb))
        return false;
    } else {
      payload = avail - hdr;
    }
    size_t obu_len = hdr + leb + static_cast<size_t>(payload);
    if (obu_len > avail)
      return false;
    uint32_t obu_size = static_cast<uint32_t>(obu_len + 4);
    uint32_t total = obu_size + 4;
    uint8_t header[20] = {0x00, 0x00, 0x01, 0x54, 0xFF, 0xFF, 0xFE, 0xAB, 0x00, 0x00,
                          0x00, 0x01, 0x41, 0x4D, 0x4C, 0x56, 0xD0, 0x82, 0x80, 0x00};
    header[0] = (total >> 24) & 0xff;
    header[1] = (total >> 16) & 0xff;
    header[2] = (total >> 8) & 0xff;
    header[3] = total & 0xff;
    header[4] = header[0] ^ 0xff;
    header[5] = header[1] ^ 0xff;
    header[6] = header[2] ^ 0xff;
    header[7] = header[3] ^ 0xff;
    // aom_uleb_encode_fixed_size(obu_size, 4, 4): continuation bit on the
    // first three bytes.
    for (int i = 0; i < 4; i++)
      header[16 + i] = static_cast<uint8_t>(((obu_size >> (7 * i)) & 0x7f) | (i < 3 ? 0x80 : 0));
    put(out, header, sizeof(header));
    put(out, p, obu_len);
    p += obu_len;
  }
  return true;
}

// ---------------------------------------------------------------- MPEG-1/2

void mpeg12_frame_to_aml(const uint8_t *in, size_t size, Bytes *out)
{
  out->assign(in, in + size);
  static const uint8_t tail[4] = {0x00, 0x00, 0x01, 0x00};
  put(out, tail, 4);
}

// ---------------------------------------------------------------- VC-1

namespace {

// The 22-byte frame header of WMV3 (set_header_info :1988-2090): start code
// 00 00 01 0D, the frame size and fixed markers, a checksum of bytes 4-15.
void wmv3_frame_header(Bytes *out, uint32_t frame_size)
{
  uint8_t h[22] = {0};
  h[2] = 1;
  h[3] = 0x0d;
  h[4] = 0;
  h[5] = (frame_size >> 16) & 0xff;
  h[6] = 0x88;
  h[7] = (frame_size >> 8) & 0xff;
  h[8] = frame_size & 0xff;
  h[9] = 0x88;
  h[10] = 0xff;
  h[11] = 0xff;
  h[12] = 0x88;
  h[13] = 0xff;
  h[14] = 0xff;
  h[15] = 0x88;
  unsigned sum = 0;
  for (int i = 4; i < 16; i++)
    sum += h[i];
  h[16] = (sum >> 8) & 0xff;
  h[17] = sum & 0xff;
  h[18] = 0x88;
  h[19] = (sum >> 8) & 0xff;
  h[20] = sum & 0xff;
  h[21] = 0x88;
  put(out, h, sizeof(h));
}

// The 26-byte WMV3 sequence header plus the extradata (wmv3_write_header
// :1668-1722).
void wmv3_sequence_header(Bytes *out, const uint8_t *ed, size_t ed_size, int width, int height)
{
  uint32_t data_len = static_cast<uint32_t>(ed_size + 4);
  uint8_t h[26] = {0};
  h[2] = 1;
  h[3] = 0x10;
  h[4] = 0;
  h[5] = (data_len >> 16) & 0xff;
  h[6] = 0x88;
  h[7] = (data_len >> 8) & 0xff;
  h[8] = data_len & 0xff;
  h[9] = 0x88;
  h[10] = 0xff;
  h[11] = 0xff;
  h[12] = 0x88;
  h[13] = 0xff;
  h[14] = 0xff;
  h[15] = 0x88;
  unsigned sum = 0;
  for (int i = 4; i < 16; i++)
    sum += h[i];
  h[16] = (sum >> 8) & 0xff;
  h[17] = sum & 0xff;
  h[18] = 0x88;
  h[19] = (sum >> 8) & 0xff;
  h[20] = sum & 0xff;
  h[21] = 0x88;
  h[22] = (width >> 8) & 0xff;
  h[23] = width & 0xff;
  h[24] = (height >> 8) & 0xff;
  h[25] = height & 0xff;
  put(out, h, sizeof(h));
  if (ed && ed_size)
    put(out, ed, ed_size);
}

}  // namespace

Bytes vc1_header(Vc1Kind kind, const uint8_t *ed, size_t size, int width, int height)
{
  Bytes h;
  if (kind == Vc1Kind::Simple) {
    wmv3_sequence_header(&h, ed, size, width, height);
    return h;
  }
  // wvc1_write_header: the extradata without its first byte. An extradata
  // that is a WMV3-style sequence header (00 00 01 0F with the advanced
  // profile bits) takes the wmv3 header (pre_header_feeding :1842-1850).
  if (size > 4 && !ed[0] && !ed[1] && ed[2] == 1 && ed[3] == 0x0f && (ed[4] & 3) == 3) {
    wmv3_sequence_header(&h, ed, size, width, height);
    return h;
  }
  if (size > 1)
    h.assign(ed + 1, ed + size);
  return h;
}

void vc1_frame_to_aml(Vc1Kind kind, const uint8_t *ed, size_t ed_size, int width, int height, bool keyframe,
                      const uint8_t *in, size_t size, Bytes *out)
{
  out->clear();
  if (kind == Vc1Kind::Simple) {
    if (keyframe)
      wmv3_sequence_header(out, ed, ed_size, width, height);
    wmv3_frame_header(out, static_cast<uint32_t>(size));
    put(out, in, size);
    return;
  }
  // WVC1: frames without their own start code get 00 00 01 0D (write_header
  // :757-763 skips the prefix for frames that start with 0D or 0F).
  bool has_sc = size >= 4 && in[0] == 0 && in[1] == 0 && in[2] == 1 && (in[3] == 0x0d || in[3] == 0x0f);
  if (!has_sc) {
    static const uint8_t sc[4] = {0, 0, 1, 0x0d};
    put(out, sc, 4);
  }
  put(out, in, size);
}

}  // namespace maml
