// SPDX-License-Identifier: GPL-2.0-or-later
//
// Writes a small Matroska file for the tests. The box's FFmpeg is built with
// no Matroska muxer, so the EBML is written by hand. The file has what the
// player's demux must handle on real remuxes, with fake payloads:
//   0: HEVC 3840x2160 23.976 fps, hvcC (Main 10), Dolby Vision dvcC Profile 7
//      level 6, RPU + EL + BL, compatibility id 6, PQ / BT.2020, one key
//      frame per second
//   1: AC-3 5.1 48 kHz, English, default
//   2: E-AC-3 5.1 48 kHz, German, "Commentary", commentary flag
//   3: SubRip text, English, "English SDH", hearing impaired, a cue per second
//   4: PGS, French, forced (no packets)
// SeekHead and Cues are written, so seeks are index lookups as on real
// remuxes.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace sample {

using Bytes = std::vector<uint8_t>;

inline void put_id(Bytes &b, uint32_t id)
{
  if (id >= 0x1000000)
    b.push_back(static_cast<uint8_t>(id >> 24));
  if (id >= 0x10000)
    b.push_back(static_cast<uint8_t>(id >> 16));
  if (id >= 0x100)
    b.push_back(static_cast<uint8_t>(id >> 8));
  b.push_back(static_cast<uint8_t>(id));
}

// Sizes are always written as 8-byte vints, so element sizes are fixed.
inline void put_size(Bytes &b, uint64_t n)
{
  b.push_back(0x01);
  for (int i = 6; i >= 0; i--)
    b.push_back(static_cast<uint8_t>(n >> (8 * i)));
}

inline Bytes el(uint32_t id, const Bytes &payload)
{
  Bytes b;
  put_id(b, id);
  put_size(b, payload.size());
  b.insert(b.end(), payload.begin(), payload.end());
  return b;
}

inline Bytes u(uint32_t id, uint64_t v, int width = 0)
{
  Bytes p;
  int n = width;
  if (!n) {
    n = 1;
    while (n < 8 && (v >> (8 * n)))
      n++;
  }
  for (int i = n - 1; i >= 0; i--)
    p.push_back(static_cast<uint8_t>(v >> (8 * i)));
  return el(id, p);
}

inline Bytes f64(uint32_t id, double v)
{
  uint64_t bits;
  memcpy(&bits, &v, 8);
  return u(id, bits, 8);
}

inline Bytes str(uint32_t id, const std::string &s)
{
  return el(id, Bytes(s.begin(), s.end()));
}

inline void cat(Bytes &a, const Bytes &b)
{
  a.insert(a.end(), b.begin(), b.end());
}

inline Bytes join(std::initializer_list<Bytes> parts)
{
  Bytes b;
  for (const Bytes &p : parts)
    cat(b, p);
  return b;
}

constexpr int kFrames = 240;           // 10 s of video
constexpr double kFps = 24000.0 / 1001;
constexpr int64_t kDurationMs = 10010;  // 240 frames at 23.976

inline Bytes hvcc()
{
  // HEVCDecoderConfigurationRecord: Main 10 (profile_idc 2), level 153,
  // 4:2:0, 10-bit, lengthSizeMinusOne 3, one array each of VPS, SPS, PPS
  // with dummy NAL bodies.
  Bytes b = {1, 0x02, 0x20, 0, 0, 0, 0x90, 0, 0, 0, 0, 0, 153, 0xF0, 0x00, 0xFC, 0xFD, 0xFA, 0xFA, 0, 0, 0x0F, 3};
  auto arr = [&](uint8_t type, Bytes nal) {
    b.push_back(0x80 | type);
    b.push_back(0);
    b.push_back(1);
    b.push_back(static_cast<uint8_t>(nal.size() >> 8));
    b.push_back(static_cast<uint8_t>(nal.size()));
    cat(b, nal);
  };
  arr(32, {0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF});
  arr(33, {0x42, 0x01, 0x01, 0x02, 0x20, 0x00});
  arr(34, {0x44, 0x01, 0xC1, 0x72, 0xB4, 0x62});
  return b;
}

inline Bytes dvcc()
{
  // Profile 7, level 6, rpu 1, el 1, bl 1, compatibility id 6.
  Bytes b(24, 0);
  b[0] = 1;
  b[1] = 0;
  uint16_t v = (7 << 9) | (6 << 3) | (1 << 2) | (1 << 1) | 1;
  b[2] = static_cast<uint8_t>(v >> 8);
  b[3] = static_cast<uint8_t>(v);
  b[4] = 6 << 4;
  return b;
}

// AC-3 frame header: 48 kHz, frmsizecod 20 (192 kb/s, 768 bytes), bsid 8,
// 3/2 + LFE. E-AC-3: frmsiz 383 (768 bytes), 6 blocks, 3/2 + LFE, bsid 16.
inline Bytes ac3_frame(bool eac3)
{
  Bytes f(768, 0);
  f[0] = 0x0B;
  f[1] = 0x77;
  if (!eac3) {
    f[4] = 0x14;
    f[5] = 8 << 3;
    f[6] = 0xE0 | 0x10;
  } else {
    f[2] = 0x01;
    f[3] = 0x7F;
    f[4] = 0x3F;
    f[5] = 16 << 3;
  }
  return f;
}

inline Bytes simple_block(int track, int16_t rel_ms, bool key, const Bytes &data)
{
  Bytes p;
  p.push_back(static_cast<uint8_t>(0x80 | track));
  p.push_back(static_cast<uint8_t>(rel_ms >> 8));
  p.push_back(static_cast<uint8_t>(rel_ms));
  p.push_back(key ? 0x80 : 0x00);
  cat(p, data);
  return el(0xA3, p);
}

inline Bytes block_group(int track, int16_t rel_ms, uint64_t duration_ms, const Bytes &data)
{
  Bytes p;
  p.push_back(static_cast<uint8_t>(0x80 | track));
  p.push_back(static_cast<uint8_t>(rel_ms >> 8));
  p.push_back(static_cast<uint8_t>(rel_ms));
  p.push_back(0);
  cat(p, data);
  return el(0xA0, join({el(0xA1, p), u(0x9B, duration_ms)}));
}

inline Bytes video_frame(int i)
{
  // One length-prefixed NAL: IDR_W_RADL (19) on key frames, TRAIL_R (1)
  // otherwise, then an RPU (NAL 62) as a DV Profile 7 stream carries.
  bool key = i % 24 == 0;
  Bytes b;
  Bytes nal = {static_cast<uint8_t>((key ? 19 : 1) << 1), 0x01};
  nal.resize(200, static_cast<uint8_t>(i));
  Bytes rpu = {static_cast<uint8_t>(62 << 1), 0x01, 0x19, 0x08};
  for (const Bytes *n : {&nal, &rpu}) {
    uint32_t len = static_cast<uint32_t>(n->size());
    b.push_back(static_cast<uint8_t>(len >> 24));
    b.push_back(static_cast<uint8_t>(len >> 16));
    b.push_back(static_cast<uint8_t>(len >> 8));
    b.push_back(static_cast<uint8_t>(len));
    cat(b, *n);
  }
  return b;
}

inline Bytes build()
{
  Bytes ebml = el(0x1A45DFA3, join({u(0x4286, 1), u(0x42F7, 1), u(0x42F2, 4), u(0x42F3, 8), str(0x4282, "matroska"),
                                     u(0x4287, 4), u(0x4285, 2)}));

  Bytes info = el(0x1549A966, join({u(0x2AD7B1, 1000000), f64(0x4489, static_cast<double>(kDurationMs)),
                                     str(0x4D80, "moonfin test"), str(0x5741, "moonfin test")}));

  Bytes colour = el(0x55B0, join({u(0x55BA, 16), u(0x55BB, 9), u(0x55B1, 1), u(0x55B9, 1)}));
  Bytes video_track =
      el(0xAE, join({u(0xD7, 1), u(0x73C5, 1), u(0x83, 1), u(0x88, 1), u(0x9C, 0), str(0x86, "V_MPEGH/ISO/HEVC"),
                     el(0x63A2, hvcc()), u(0x23E383, static_cast<uint64_t>(1e9 / kFps)),
                     el(0xE0, join({u(0xB0, 3840), u(0xBA, 2160), colour})),
                     el(0x41E4, join({u(0x41E7, 0x64766343), el(0x41ED, dvcc())}))}));
  Bytes ac3_track = el(0xAE, join({u(0xD7, 2), u(0x73C5, 2), u(0x83, 2), u(0x88, 1), u(0x9C, 0), str(0x22B59C, "eng"),
                                   str(0x86, "A_AC3"), el(0xE1, join({f64(0xB5, 48000.0), u(0x9F, 6)}))}));
  Bytes eac3_track =
      el(0xAE, join({u(0xD7, 3), u(0x73C5, 3), u(0x83, 2), u(0x88, 0), u(0x9C, 0), str(0x22B59C, "ger"),
                     str(0x536E, "Commentary"), u(0x55AF, 1), str(0x86, "A_EAC3"),
                     el(0xE1, join({f64(0xB5, 48000.0), u(0x9F, 6)}))}));
  Bytes srt_track = el(0xAE, join({u(0xD7, 4), u(0x73C5, 4), u(0x83, 0x11), u(0x88, 0), u(0x9C, 0),
                                   str(0x22B59C, "eng"), str(0x536E, "English SDH"), u(0x55AB, 1),
                                   str(0x86, "S_TEXT/UTF8")}));
  Bytes pgs_track = el(0xAE, join({u(0xD7, 5), u(0x73C5, 5), u(0x83, 0x11), u(0x88, 0), u(0x55AA, 1), u(0x9C, 0),
                                   str(0x22B59C, "fre"), str(0x86, "S_HDMV/PGS")}));
  Bytes tracks = el(0x1654AE6B, join({video_track, ac3_track, eac3_track, srt_track, pgs_track}));

  // One cluster per second of video.
  std::vector<Bytes> clusters;
  std::vector<uint64_t> cluster_ms;
  int audio_frame = 0;
  for (int c = 0; c * 24 < kFrames; c++) {
    uint64_t t0 = static_cast<uint64_t>(c * 24 * 1000 / kFps + 0.5);
    Bytes body = u(0xE7, t0);
    uint64_t t_end = static_cast<uint64_t>((c + 1) * 24 * 1000 / kFps + 0.5);
    for (int i = c * 24; i < (c + 1) * 24 && i < kFrames; i++) {
      uint64_t vt = static_cast<uint64_t>(i * 1000 / kFps + 0.5);
      cat(body, simple_block(1, static_cast<int16_t>(vt - t0), i % 24 == 0, video_frame(i)));
      // Audio frames of 32 ms up to this video frame's time.
      while (static_cast<uint64_t>(audio_frame) * 32 <= vt && static_cast<uint64_t>(audio_frame) * 32 < t_end) {
        int16_t rel = static_cast<int16_t>(audio_frame * 32 - static_cast<int64_t>(t0));
        cat(body, simple_block(2, rel, true, ac3_frame(false)));
        cat(body, simple_block(3, rel, true, ac3_frame(true)));
        audio_frame++;
      }
    }
    std::string text = "Cue " + std::to_string(c) + "\nsecond line";
    cat(body, block_group(4, 100, 800, Bytes(text.begin(), text.end())));
    clusters.push_back(el(0x1F43B675, body));
    cluster_ms.push_back(t0);
  }

  // Layout of the segment payload: SeekHead, Info, Tracks, Clusters, Cues.
  auto seekhead = [&](uint64_t info_pos, uint64_t tracks_pos, uint64_t cues_pos) {
    auto seek = [&](uint32_t id, uint64_t pos) {
      Bytes idb;
      put_id(idb, id);
      return el(0x4DBB, join({el(0x53AB, idb), u(0x53AC, pos, 8)}));
    };
    return el(0x114D9B74, join({seek(0x1549A966, info_pos), seek(0x1654AE6B, tracks_pos), seek(0x1C53BB6B, cues_pos)}));
  };
  Bytes sh = seekhead(0, 0, 0);
  uint64_t pos = sh.size();
  uint64_t info_pos = pos;
  pos += info.size();
  uint64_t tracks_pos = pos;
  pos += tracks.size();
  std::vector<uint64_t> cluster_pos;
  for (const Bytes &c : clusters) {
    cluster_pos.push_back(pos);
    pos += c.size();
  }
  uint64_t cues_pos = pos;
  Bytes cue_body;
  for (size_t i = 0; i < clusters.size(); i++)
    cat(cue_body, el(0xBB, join({u(0xB3, cluster_ms[i]), el(0xB7, join({u(0xF7, 1), u(0xF1, cluster_pos[i], 8)}))})));
  Bytes cues = el(0x1C53BB6B, cue_body);
  sh = seekhead(info_pos, tracks_pos, cues_pos);

  Bytes seg_body = join({sh, info, tracks});
  for (const Bytes &c : clusters)
    cat(seg_body, c);
  cat(seg_body, cues);
  return join({ebml, el(0x18538067, seg_body)});
}

inline bool write(const std::string &path)
{
  Bytes b = build();
  FILE *f = fopen(path.c_str(), "wb");
  if (!f)
    return false;
  bool ok = fwrite(b.data(), 1, b.size(), f) == b.size();
  return fclose(f) == 0 && ok;
}

}  // namespace sample
