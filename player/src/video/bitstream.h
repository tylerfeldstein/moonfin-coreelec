// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the Amlogic decoder is fed: Annex B for HEVC and H.264 (from the
// hvcC/avcC length-prefixed form of Matroska and MP4), AV1 OBUs in the
// Amlogic frame wrapper, MPEG-2 frames with their end marker, VC-1 with its
// start-code prefixes. Profile 7 is never converted: NAL 62 (RPU) and 63
// (EL) are kept as they come.
//
// Ported from an earlier test program (HEVC, proven on the box) and CoreELEC
// Kodi aml-5.15.196-22.0 @ 7f0e2c6a: xbmc/utils/BitstreamConverter.cpp
// (:1113-1175 hvcC, :1355-1574 access units and start codes) and
// xbmc/cores/VideoPlayer/DVDCodecs/Video/AMLCodec.cpp (av1_parser_frame and
// av1_write_obu_with_header :1213-1460, mpeg12_add_frame_dec_info :1153,
// wvc1/wmv3 headers :1668-1750, set_header_info :1969-2134). Copyright (C)
// 2005-2018 Team Kodi, GPL-2.0-or-later.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace maml {

using Bytes = std::vector<uint8_t>;

// One NAL unit found in an access unit (pointing into the input).
struct NalRef {
  const uint8_t *data = nullptr;  // starts at the NAL header
  size_t size = 0;
};

// Splits an access unit into NAL units: length-prefixed (length_size 1..4)
// or Annex B (length_size 0). False on a malformed length.
bool split_nals(const uint8_t *in, size_t size, int length_size, std::vector<NalRef> *out);

// ---- HEVC

constexpr int kHevcNalSeiPrefix = 39;
constexpr int kHevcNalRpu = 62;  // Dolby Vision RPU (UNSPEC62)
constexpr int kHevcNalEl = 63;   // Dolby Vision enhancement layer (UNSPEC63)

inline int hevc_nal_type(const uint8_t *nal) { return (nal[0] >> 1) & 0x3f; }
inline int hevc_layer_id(const uint8_t *nal) { return ((nal[0] & 1) << 5) | (nal[1] >> 3); }

// hvcC extradata to Annex B: VPS, SPS and PPS with nuh_layer_id 0, each
// behind 00 00 00 01. Extradata that is already Annex B is copied, with
// length_size 0. Also returns the first SPS (layer 0) for hevc_sps_vui.
bool hevc_extradata_to_annexb(const uint8_t *ed, size_t size, Bytes *out, int *length_size, Bytes *first_sps);

struct HevcAuStats {
  int rpu = 0, el = 0, layer_dropped = 0, nals = 0;
  int hdr10plus_sei = 0;       // HDR10+ SEI messages seen
  int hdr10plus_removed = 0;   // of those, removed (sink without HDR10+)
  int dovi_removed = 0;        // NAL 62/63 removed (dv policy off)
};

struct HevcAuOptions {
  bool remove_dovi = false;       // drop NAL 62 and 63 (base layer only; Kodi SetRemoveDovi)
  bool remove_hdr10plus = false;  // drop the HDR10+ SEI message (Kodi SetRemoveHdr10Plus)
};

// One HEVC access unit to Annex B (BitstreamConverter.cpp:1355-1574): NAL
// units with nuh_layer_id > 0 are dropped; NAL 62 and 63 are kept (unless
// remove_dovi); the first NAL and every NAL 62 get 00 00 00 01, the rest
// 00 00 01. *rpu (optional) receives the first NAL 62 (its two header bytes
// included), for the RPU parser.
bool hevc_au_to_annexb(const uint8_t *in, size_t size, int length_size, const HevcAuOptions &opt, Bytes *out,
                       HevcAuStats *stats, Bytes *rpu);

// True when an SEI NAL (type 39, header included) carries an HDR10+
// message (user_data_registered_itu_t_t35, country 0xB5, provider 0x003C,
// oriented code 0x0001, application 4).
bool hevc_sei_has_hdr10plus(const uint8_t *nal, size_t size);
// The SEI NAL without its HDR10+ message(s); empty when nothing is left.
Bytes hevc_sei_without_hdr10plus(const uint8_t *nal, size_t size);

// ---- H.264

// avcC extradata to Annex B: every SPS and PPS behind 00 00 00 01.
bool avc_extradata_to_annexb(const uint8_t *ed, size_t size, Bytes *out, int *length_size);
// One access unit to Annex B: 00 00 00 01 for the first NAL and for SPS/PPS,
// 00 00 01 for the rest.
bool avc_au_to_annexb(const uint8_t *in, size_t size, int length_size, Bytes *out);

// ---- AV1 (AMLCodec.cpp av1_parser_frame, Section 5 low-overhead format)

// Every OBU of a temporal unit behind the 20-byte Amlogic header (big-endian
// size, its complement, 00 00 00 01, "AMLV", the size again as a 4-byte
// leb128). False on a malformed OBU.
bool av1_frame_to_aml(const uint8_t *in, size_t size, Bytes *out);

// ---- MPEG-1/2 (frame mode): the frame followed by 00 00 01 00.
void mpeg12_frame_to_aml(const uint8_t *in, size_t size, Bytes *out);

// ---- VC-1

enum class Vc1Kind { Advanced, Simple };  // WVC1 (and VC-1, WMVA) / WMV3
// The header written once at open (pre_header_feeding).
Bytes vc1_header(Vc1Kind kind, const uint8_t *ed, size_t size, int width, int height);
// One frame with what set_header_info puts before it: WVC1 frames that do
// not start with a frame or sequence start code get 00 00 01 0D; WMV3
// frames get the 22-byte frame header (the sequence header first on key
// frames).
void vc1_frame_to_aml(Vc1Kind kind, const uint8_t *ed, size_t ed_size, int width, int height, bool keyframe,
                      const uint8_t *in, size_t size, Bytes *out);

// ---- RBSP helpers (also used by the SPS and RPU parsers)

// Removes emulation prevention bytes (00 00 03 -> 00 00).
Bytes nal_to_rbsp(const uint8_t *nal, size_t size);
// Adds them back.
Bytes rbsp_to_nal(const uint8_t *rbsp, size_t size);

}  // namespace maml
