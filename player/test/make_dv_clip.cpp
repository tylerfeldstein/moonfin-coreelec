// SPDX-License-Identifier: GPL-2.0-or-later
//
// make_dv_clip [options] IN.mkv OUT.mkv
//
// Turns an ffmpeg-made Matroska clip (real HEVC from x265 plus real audio and
// text subtitles, see test/media/make_media.sh and make_shape_clips.sh) into
// the layout a UHD Blu-ray or WEB-DL remux has for the demuxer:
//   - the video track gets a Dolby Vision configuration record in a
//     BlockAdditionMapping ('dvcC' for Profile 7, 'dvvC' for Profile 8);
//   - each video frame keeps its base-layer NALs and gets, for Profile 7, an
//     enhancement layer NAL (type 63) and an RPU NAL (type 62) appended in
//     that order, as single-track (MakeMKV) dual-layer remuxes carry them;
//     for Profile 8.1 an RPU NAL only;
//   - every other track is copied unchanged;
//   - a PGS track (French, forced) is added with one real display set per
//     second (palette, RLE bitmap 320x60) and a clear after 800 ms.
// The box's FFmpeg has no Matroska muxer, so the file is written by hand
// with the EBML helpers of sample_mkv.h, with Cues on the video key frames.
//
// Options:
//   --dv p7-placeholder  (default) Profile 7 record, EL NAL and a placeholder
//                        RPU that does not parse (the default clip)
//   --dv p7fel | p7mel   Profile 7 with a real RPU (src/video/test/bitwriter.h,
//                        FFmpeg dovi_rpudec syntax) whose NLQ makes it FEL or
//                        MEL by libdovi's rule
//   --dv p81             Profile 8.1 (dvvC, compatibility 1), RPU only
//   --dv none            no Dolby Vision (HDR10 or SDR remux shapes)
//   --hdr10plus          an HDR10+ SEI (ITU-T T.35, B5 003C 0001 04) in front
//                        of the first slice of every frame, made with
//                        libavutil's av_dynamic_hdr_plus_to_t35
//   --no-pgs             no PGS track
//   --cover FILE.jpg     a Matroska attachment (image/jpeg), which libavformat
//                        lists as an attached-picture video stream, as the
//                        HDR10 remux has
//
// What this clip is NOT: the EL NAL carries a copy of the base layer's first
// slice bytes, so it does not decode; the generated RPUs carry reshaping and
// NLQ data but no meaningful DM metadata. They exist so that demux, packet
// flow, NAL handling (Annex B conversion with NAL 62/63 kept) and the FEL/MEL
// decision see the real layout.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mem.h>
}

#include "bitwriter.h"
#include "sample_mkv.h"

using sample::Bytes;
using sample::cat;
using sample::el;
using sample::f64;
using sample::join;
using sample::str;
using sample::u;

namespace {

struct Block {
  int track = 0;  // Matroska track number
  int64_t pts_ms = 0;
  int64_t dts_ms = 0;
  int64_t dur_ms = 0;
  int64_t order = 0;  // interleaving key: dts, never decreasing within a track
  bool key = false;
  bool video = false;
  bool with_duration = false;  // BlockGroup with BlockDuration (subtitles)
  Bytes data;
};

const char *codec_id(AVCodecID id)
{
  switch (id) {
  case AV_CODEC_ID_HEVC: return "V_MPEGH/ISO/HEVC";
  case AV_CODEC_ID_H264: return "V_MPEG4/ISO/AVC";
  case AV_CODEC_ID_AV1: return "V_AV1";
  case AV_CODEC_ID_TRUEHD: return "A_TRUEHD";
  case AV_CODEC_ID_EAC3: return "A_EAC3";
  case AV_CODEC_ID_AC3: return "A_AC3";
  case AV_CODEC_ID_DTS: return "A_DTS";
  case AV_CODEC_ID_AAC: return "A_AAC";
  case AV_CODEC_ID_FLAC: return "A_FLAC";
  case AV_CODEC_ID_SUBRIP: return "S_TEXT/UTF8";
  case AV_CODEC_ID_ASS: return "S_TEXT/ASS";
  case AV_CODEC_ID_HDMV_PGS_SUBTITLE: return "S_HDMV/PGS";
  default: return nullptr;
  }
}

enum class Dv { P7Placeholder, P7Fel, P7Mel, P81, None };

struct Opts {
  Dv dv = Dv::P7Placeholder;
  bool hdr10plus = false;
  bool pgs = true;
  std::string cover;
};

bool is_p7(Dv d) { return d == Dv::P7Placeholder || d == Dv::P7Fel || d == Dv::P7Mel; }

// The 24-byte DOVIDecoderConfigurationRecord.
Bytes dv_config(const Opts &o)
{
  Bytes b(24, 0);
  b[0] = 1;  // dv_version_major
  b[1] = 0;
  bool p7 = is_p7(o.dv);
  int profile = p7 ? 7 : 8;
  int el = p7 ? 1 : 0;
  uint16_t v = static_cast<uint16_t>((profile << 9) | (6 << 3) | (1 << 2) | (el << 1) | 1);  // level 6, rpu, el, bl
  b[2] = static_cast<uint8_t>(v >> 8);
  b[3] = static_cast<uint8_t>(v);
  b[4] = static_cast<uint8_t>((p7 ? 6 : 1) << 4);  // dv_bl_signal_compatibility_id
  return b;
}

// HDR10+ (SMPTE ST 2094-40) as an HEVC prefix SEI NAL: payload type 4,
// user_data_registered_itu_t_t35 with country 0xB5, provider 0x003C,
// oriented code 0x0001, application identifier 4. av_dynamic_hdr_plus_to_t35
// writes what follows the application identifier.
Bytes hdr10plus_sei(int64_t frame)
{
  size_t sz = 0;
  AVDynamicHDRPlus *h = av_dynamic_hdr_plus_alloc(&sz);
  if (!h)
    return {};
  h->itu_t_t35_country_code = 0xB5;
  h->application_version = 1;
  h->num_windows = 1;
  h->targeted_system_display_maximum_luminance = AVRational{400, 1};
  AVHDRPlusColorTransformParams &p = h->params[0];
  for (int c = 0; c < 3; c++)
    p.maxscl[c] = AVRational{static_cast<int>(20000 + (frame % 24) * 1000), 100000};
  p.average_maxrgb = AVRational{8000, 100000};
  p.num_distribution_maxrgb_percentiles = 3;
  static const uint8_t kPct[3] = {1, 50, 99};
  for (int i = 0; i < 3; i++) {
    p.distribution_maxrgb[i].percentage = kPct[i];
    p.distribution_maxrgb[i].percentile = AVRational{1000 * (i + 1) * 5, 100000};
  }
  p.fraction_bright_pixels = AVRational{0, 1000};
  uint8_t *t35 = nullptr;
  size_t t35_size = 0;
  int r = av_dynamic_hdr_plus_to_t35(h, &t35, &t35_size);
  av_free(h);
  if (r < 0)
    return {};
  Bytes payload = {0xB5, 0x00, 0x3C, 0x00, 0x01, 0x04};
  payload.insert(payload.end(), t35, t35 + t35_size);
  av_free(t35);
  Bytes rbsp = {4};  // payloadType
  size_t n = payload.size();
  while (n >= 255) {
    rbsp.push_back(0xFF);
    n -= 255;
  }
  rbsp.push_back(static_cast<uint8_t>(n));
  cat(rbsp, payload);
  rbsp.push_back(0x80);  // rbsp_trailing_bits
  Bytes nal = {static_cast<uint8_t>(39 << 1), 0x01};
  Bytes ep = maml::rbsp_to_nal(rbsp.data(), rbsp.size());
  cat(nal, ep);
  return nal;
}

void put_nal(Bytes &out, const Bytes &nal, int len_size)
{
  uint32_t n = static_cast<uint32_t>(nal.size());
  for (int i = len_size - 1; i >= 0; i--)
    out.push_back(static_cast<uint8_t>(n >> (8 * i)));
  cat(out, nal);
}

// Rewrites a length-prefixed HEVC access unit: the HDR10+ SEI goes in front
// of the first slice, the EL (63) and RPU (62) NALs at the end.
Bytes rewrite_au(const uint8_t *d, int size, int len_size, int64_t frame, const Opts &o, const Bytes &rpu_nal)
{
  Bytes out;
  Bytes first_vcl;
  bool sei_done = !o.hdr10plus;
  for (int p = 0; p + len_size <= size;) {
    uint32_t n = 0;
    for (int i = 0; i < len_size; i++)
      n = (n << 8) | d[p + i];
    int start = p;
    p += len_size;
    if (n == 0 || p + static_cast<int>(n) > size) {
      out.insert(out.end(), d + start, d + size);
      break;
    }
    int type = (d[p] >> 1) & 0x3f;
    if (type < 32 && !sei_done) {
      put_nal(out, hdr10plus_sei(frame), len_size);
      sei_done = true;
    }
    if (type < 32 && first_vcl.empty())
      first_vcl.assign(d + p + 2, d + p + std::min<uint32_t>(n, 66));
    out.insert(out.end(), d + start, d + p + n);
    p += static_cast<int>(n);
  }
  if (is_p7(o.dv)) {
    Bytes el_nal = {static_cast<uint8_t>(63 << 1), 0x01};
    cat(el_nal, first_vcl);
    put_nal(out, el_nal, len_size);
  }
  if (o.dv == Dv::P7Placeholder) {
    // Placeholder RPU: rpu_type 0x19 (the prefix real RPUs start with), then
    // a marker and the frame number. Not a parseable RPU.
    Bytes rpu = {static_cast<uint8_t>(62 << 1), 0x01, 0x19, 'M', 'A', 'M', 'L'};
    for (int i = 3; i >= 0; i--)
      rpu.push_back(static_cast<uint8_t>(frame >> (8 * i)));
    rpu.push_back(0x80);
    put_nal(out, rpu, len_size);
  } else if (o.dv != Dv::None) {
    put_nal(out, rpu_nal, len_size);
  }
  return out;
}

// ---- PGS (Matroska stores the segments without the "PG" header)

void seg(Bytes &b, uint8_t type, const Bytes &payload)
{
  b.push_back(type);
  b.push_back(static_cast<uint8_t>(payload.size() >> 8));
  b.push_back(static_cast<uint8_t>(payload.size()));
  cat(b, payload);
}

void be16(Bytes &b, int v)
{
  b.push_back(static_cast<uint8_t>(v >> 8));
  b.push_back(static_cast<uint8_t>(v));
}

// RLE line of a bitmap: color 1 frame, color 2 fill, transparent gaps.
Bytes pgs_rle(int w, int h, int n)
{
  Bytes r;
  auto run = [&](int color, int len) {
    while (len > 0) {
      int l = std::min(len, 16383);
      if (color == 0) {
        r.push_back(0);
        if (l < 64)
          r.push_back(static_cast<uint8_t>(l));
        else {
          r.push_back(static_cast<uint8_t>(0x40 | (l >> 8)));
          r.push_back(static_cast<uint8_t>(l));
        }
      } else if (l < 3) {
        for (int i = 0; i < l; i++)
          r.push_back(static_cast<uint8_t>(color));
      } else {
        r.push_back(0);
        if (l < 64)
          r.push_back(static_cast<uint8_t>(0x80 | l));
        else {
          r.push_back(static_cast<uint8_t>(0xC0 | (l >> 8)));
          r.push_back(static_cast<uint8_t>(l));
        }
        r.push_back(static_cast<uint8_t>(color));
      }
      len -= l;
    }
  };
  for (int y = 0; y < h; y++) {
    if (y < 4 || y >= h - 4) {
      run(1, w);
    } else {
      run(1, 4);
      // A bar whose length shows the cue number, so frames differ.
      int bar = std::min(w - 8, 20 + (n % 10) * 28);
      run(2, bar);
      run(0, w - 8 - bar);
      run(1, 4);
    }
    r.push_back(0);
    r.push_back(0);
  }
  return r;
}

Bytes pgs_show(int canvas_w, int canvas_h, int n)
{
  const int w = 320, h = 60;
  int x = (canvas_w - w) / 2, y = canvas_h - h - canvas_h / 10;
  Bytes b, p;
  be16(p, canvas_w);
  be16(p, canvas_h);
  p.push_back(0x10);
  be16(p, n * 2);
  p.push_back(0x80);  // epoch start
  p.push_back(0);
  p.push_back(0);
  p.push_back(1);  // one object
  be16(p, 0);
  p.push_back(0);
  p.push_back(0);
  be16(p, x);
  be16(p, y);
  seg(b, 0x16, p);
  p.clear();
  p.push_back(1);
  p.push_back(0);
  be16(p, x);
  be16(p, y);
  be16(p, w);
  be16(p, h);
  seg(b, 0x17, p);
  p.clear();
  p.push_back(0);
  p.push_back(0);
  // id, Y, Cr, Cb, A: 1 white opaque, 2 yellow-ish, 0 left transparent.
  static const uint8_t kPalette[2][5] = {{1, 235, 128, 128, 255}, {2, 210, 146, 16, 200}};
  for (const auto &e : kPalette)
    p.insert(p.end(), e, e + 5);
  seg(b, 0x14, p);
  p.clear();
  Bytes rle = pgs_rle(w, h, n);
  be16(p, 0);
  p.push_back(0);
  p.push_back(0xC0);  // first and last fragment
  uint32_t len = static_cast<uint32_t>(rle.size() + 4);
  p.push_back(static_cast<uint8_t>(len >> 16));
  p.push_back(static_cast<uint8_t>(len >> 8));
  p.push_back(static_cast<uint8_t>(len));
  be16(p, w);
  be16(p, h);
  cat(p, rle);
  seg(b, 0x15, p);
  seg(b, 0x80, {});
  return b;
}

Bytes pgs_clear(int canvas_w, int canvas_h, int n)
{
  Bytes b, p;
  be16(p, canvas_w);
  be16(p, canvas_h);
  p.push_back(0x10);
  be16(p, n * 2 + 1);
  p.push_back(0x00);  // normal
  p.push_back(0);
  p.push_back(0);
  p.push_back(0);  // no objects
  seg(b, 0x16, p);
  p.clear();
  p.push_back(1);
  p.push_back(0);
  be16(p, 0);
  be16(p, 0);
  be16(p, 320);
  be16(p, 60);
  seg(b, 0x17, p);
  seg(b, 0x80, {});
  return b;
}

std::string meta(const AVStream *st, const char *k)
{
  const AVDictionaryEntry *e = av_dict_get(st->metadata, k, nullptr, 0);
  return e ? e->value : "";
}

}  // namespace

int main(int argc, char **argv)
{
  Opts o;
  std::vector<std::string> files;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    if (a == "--dv" && i + 1 < argc) {
      std::string v = argv[++i];
      if (v == "p7-placeholder")
        o.dv = Dv::P7Placeholder;
      else if (v == "p7fel")
        o.dv = Dv::P7Fel;
      else if (v == "p7mel")
        o.dv = Dv::P7Mel;
      else if (v == "p81")
        o.dv = Dv::P81;
      else if (v == "none")
        o.dv = Dv::None;
      else {
        fprintf(stderr, "make_dv_clip: unknown --dv %s\n", v.c_str());
        return 2;
      }
    } else if (a == "--hdr10plus") {
      o.hdr10plus = true;
    } else if (a == "--no-pgs") {
      o.pgs = false;
    } else if (a == "--cover" && i + 1 < argc) {
      o.cover = argv[++i];
    } else {
      files.push_back(a);
    }
  }
  if (files.size() != 2) {
    fprintf(stderr,
            "usage: make_dv_clip [--dv p7-placeholder|p7fel|p7mel|p81|none] [--hdr10plus] [--no-pgs]\n"
            "                    [--cover FILE.jpg] IN.mkv OUT.mkv\n");
    return 2;
  }
  Bytes rpu_nal;
  if (o.dv == Dv::P7Fel)
    rpu_nal = test::make_rpu_nal(test::rpu_p7_fel());
  else if (o.dv == Dv::P7Mel)
    rpu_nal = test::make_rpu_nal(test::rpu_p7_mel());
  else if (o.dv == Dv::P81)
    rpu_nal = test::make_rpu_nal(test::rpu_p81());
  if (o.hdr10plus && hdr10plus_sei(0).empty()) {
    fprintf(stderr, "make_dv_clip: av_dynamic_hdr_plus_to_t35 failed\n");
    return 1;
  }
  Bytes cover;
  if (!o.cover.empty()) {
    FILE *cf = fopen(o.cover.c_str(), "rb");
    if (!cf) {
      fprintf(stderr, "make_dv_clip: cannot read %s\n", o.cover.c_str());
      return 1;
    }
    uint8_t buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), cf)) > 0)
      cover.insert(cover.end(), buf, buf + n);
    fclose(cf);
  }
  const char *in_path = files[0].c_str();
  const char *out_path = files[1].c_str();
  AVFormatContext *in = nullptr;
  if (avformat_open_input(&in, in_path, nullptr, nullptr) < 0) {
    fprintf(stderr, "make_dv_clip: cannot open %s\n", in_path);
    return 1;
  }
  if (avformat_find_stream_info(in, nullptr) < 0) {
    fprintf(stderr, "make_dv_clip: no stream info\n");
    return 1;
  }

  std::map<int, int> track_of;  // input stream -> Matroska track number
  int video_stream = -1, len_size = 4, canvas_w = 1920, canvas_h = 1080;
  Bytes tracks_body;
  for (unsigned i = 0; i < in->nb_streams; i++) {
    AVStream *st = in->streams[i];
    AVCodecParameters *cp = st->codecpar;
    const char *cid = codec_id(cp->codec_id);
    if (!cid) {
      fprintf(stderr, "make_dv_clip: stream %u (%s) skipped\n", i, avcodec_get_name(cp->codec_id));
      continue;
    }
    int tn = static_cast<int>(track_of.size()) + 1;
    track_of[static_cast<int>(i)] = tn;
    int type = cp->codec_type == AVMEDIA_TYPE_VIDEO ? 1 : cp->codec_type == AVMEDIA_TYPE_AUDIO ? 2 : 0x11;
    Bytes t = join({u(0xD7, tn), u(0x73C5, tn), u(0x83, type), u(0x9C, 0), str(0x86, cid)});
    cat(t, u(0x88, (type == 1 || (st->disposition & AV_DISPOSITION_DEFAULT)) ? 1 : 0));
    if (st->disposition & AV_DISPOSITION_FORCED)
      cat(t, u(0x55AA, 1));
    if (st->disposition & AV_DISPOSITION_HEARING_IMPAIRED)
      cat(t, u(0x55AB, 1));
    if (st->disposition & AV_DISPOSITION_COMMENT)
      cat(t, u(0x55AF, 1));
    std::string lang = meta(st, "language"), title = meta(st, "title");
    if (!lang.empty())
      cat(t, str(0x22B59C, lang));
    if (!title.empty())
      cat(t, str(0x536E, title));
    if (cp->extradata_size > 0)
      cat(t, el(0x63A2, Bytes(cp->extradata, cp->extradata + cp->extradata_size)));
    if (type == 1) {
      if (video_stream < 0 && cp->codec_id == AV_CODEC_ID_HEVC) {
        video_stream = static_cast<int>(i);
        if (cp->extradata_size > 21 && cp->extradata[0] == 1)
          len_size = (cp->extradata[21] & 3) + 1;
        canvas_w = cp->width;
        canvas_h = cp->height;
      }
      AVRational fr = st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate;
      if (fr.num)
        cat(t, u(0x23E383, static_cast<uint64_t>(1e9 * fr.den / fr.num)));
      Bytes colour = join({u(0x55BA, cp->color_trc), u(0x55BB, cp->color_primaries), u(0x55B1, cp->color_space),
                           u(0x55B9, cp->color_range == AVCOL_RANGE_JPEG ? 2 : 1)});
      cat(t, el(0xE0, join({u(0xB0, cp->width), u(0xBA, cp->height), el(0x55B0, colour)})));
      if (static_cast<int>(i) == video_stream && o.dv != Dv::None)
        cat(t, el(0x41E4, join({u(0x41E7, is_p7(o.dv) ? 0x64766343 : 0x64767643), el(0x41ED, dv_config(o))})));
    } else if (type == 2) {
      cat(t, el(0xE1, join({f64(0xB5, cp->sample_rate), u(0x9F, cp->ch_layout.nb_channels)})));
    }
    cat(tracks_body, el(0xAE, t));
  }
  if (video_stream < 0) {
    fprintf(stderr, "make_dv_clip: no HEVC video stream\n");
    return 1;
  }
  int pgs_track = static_cast<int>(track_of.size()) + 1;
  if (o.pgs)
    cat(tracks_body, el(0xAE, join({u(0xD7, pgs_track), u(0x73C5, pgs_track), u(0x83, 0x11), u(0x9C, 0), u(0x88, 0),
                                     u(0x55AA, 1), str(0x22B59C, "fre"), str(0x536E, "Forced"),
                                     str(0x86, "S_HDMV/PGS")})));

  std::vector<Block> blocks;
  std::map<int, int64_t> last_order;
  AVPacket *pkt = av_packet_alloc();
  int64_t frame = 0, end_ms = 0;
  while (av_read_frame(in, pkt) >= 0) {
    auto it = track_of.find(pkt->stream_index);
    if (it == track_of.end()) {
      av_packet_unref(pkt);
      continue;
    }
    AVStream *st = in->streams[pkt->stream_index];
    AVRational ms{1, 1000};
    Block b;
    b.track = it->second;
    int64_t pts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
    int64_t dts = pkt->dts != AV_NOPTS_VALUE ? pkt->dts : pts;
    b.pts_ms = av_rescale_q(pts, st->time_base, ms);
    b.dts_ms = av_rescale_q(dts, st->time_base, ms);
    // The Matroska demuxer gives no dts for the first frames of a stream
    // with B-frames; those keep their read order at the front. A track's
    // packets never change order.
    auto lo = last_order.emplace(pkt->stream_index, INT64_MIN).first;
    b.order = pkt->dts != AV_NOPTS_VALUE ? std::max(lo->second, b.dts_ms) : lo->second;
    lo->second = b.order;
    b.dur_ms = av_rescale_q(pkt->duration, st->time_base, ms);
    b.key = pkt->flags & AV_PKT_FLAG_KEY;
    b.video = pkt->stream_index == video_stream;
    b.with_duration = st->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE;
    if (b.video)
      b.data = rewrite_au(pkt->data, pkt->size, len_size, frame++, o, rpu_nal);
    else
      b.data.assign(pkt->data, pkt->data + pkt->size);
    end_ms = std::max(end_ms, b.pts_ms + b.dur_ms);
    blocks.push_back(std::move(b));
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  avformat_close_input(&in);

  for (int s = 0; o.pgs && s * 1000 + 200 < end_ms; s++) {
    Block show;
    show.track = pgs_track;
    show.pts_ms = show.dts_ms = show.order = s * 1000 + 200;
    show.key = true;
    show.data = pgs_show(canvas_w, canvas_h, s);
    Block clear = show;
    clear.pts_ms = clear.dts_ms = clear.order = s * 1000 + 1000;
    clear.data = pgs_clear(canvas_w, canvas_h, s);
    blocks.push_back(show);
    if (clear.pts_ms < end_ms)
      blocks.push_back(clear);
  }
  std::stable_sort(blocks.begin(), blocks.end(), [](const Block &a, const Block &b) { return a.order < b.order; });

  // Clusters start at each video key frame.
  std::vector<Bytes> clusters;
  std::vector<uint64_t> cluster_ms;
  Bytes body;
  int64_t t0 = -1;
  auto flush_cluster = [&] {
    if (t0 >= 0) {
      clusters.push_back(el(0x1F43B675, body));
      cluster_ms.push_back(static_cast<uint64_t>(t0));
    }
    body.clear();
  };
  for (const Block &b : blocks) {
    // Relative block times are signed 16-bit: B-frames before the key
    // frame's time are legal, a gap above 30 s is not.
    if (t0 < 0 || (b.video && b.key) || b.pts_ms - t0 > 30000 || b.pts_ms - t0 < -30000) {
      flush_cluster();
      t0 = std::max<int64_t>(0, std::min(b.pts_ms, b.dts_ms));
      body = u(0xE7, static_cast<uint64_t>(t0));
    }
    int16_t rel = static_cast<int16_t>(b.pts_ms - t0);
    if (b.with_duration)
      cat(body, sample::block_group(b.track, rel, static_cast<uint64_t>(std::max<int64_t>(b.dur_ms, 1)), b.data));
    else
      cat(body, sample::simple_block(b.track, rel, b.key, b.data));
  }
  flush_cluster();

  Bytes ebml = el(0x1A45DFA3, join({u(0x4286, 1), u(0x42F7, 1), u(0x42F2, 4), u(0x42F3, 8), str(0x4282, "matroska"),
                                     u(0x4287, 4), u(0x4285, 2)}));
  Bytes info = el(0x1549A966, join({u(0x2AD7B1, 1000000), f64(0x4489, static_cast<double>(end_ms)),
                                     str(0x4D80, "moonfin make_dv_clip"), str(0x5741, "moonfin make_dv_clip")}));
  Bytes tracks = el(0x1654AE6B, tracks_body);
  // A cover image as a Matroska attachment (after Tracks, before the
  // clusters, where remux tools put it).
  Bytes attachments;
  if (!cover.empty())
    attachments = el(0x1941A469, el(0x61A7, join({str(0x466E, "cover.jpg"), str(0x4660, "image/jpeg"),
                                                   el(0x465C, cover), u(0x46AE, 0x4D41414C434F5652ull)})));
  auto seekhead = [&](uint64_t info_pos, uint64_t tracks_pos, uint64_t cues_pos) {
    auto seek = [&](uint32_t id, uint64_t pos) {
      Bytes idb;
      sample::put_id(idb, id);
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
  pos += attachments.size();
  std::vector<uint64_t> cluster_pos;
  for (const Bytes &c : clusters) {
    cluster_pos.push_back(pos);
    pos += c.size();
  }
  uint64_t cues_pos = pos;
  Bytes cue_body;
  int vtrack = track_of[video_stream];
  for (size_t i = 0; i < clusters.size(); i++)
    cat(cue_body, el(0xBB, join({u(0xB3, cluster_ms[i]),
                                 el(0xB7, join({u(0xF7, static_cast<uint64_t>(vtrack)), u(0xF1, cluster_pos[i], 8)}))})));
  Bytes cues = el(0x1C53BB6B, cue_body);
  sh = seekhead(info_pos, tracks_pos, cues_pos);
  Bytes seg_body = join({sh, info, tracks, attachments});
  for (const Bytes &c : clusters)
    cat(seg_body, c);
  cat(seg_body, cues);
  Bytes file = join({ebml, el(0x18538067, seg_body)});

  FILE *f = fopen(out_path, "wb");
  if (!f || fwrite(file.data(), 1, file.size(), f) != file.size() || fclose(f) != 0) {
    fprintf(stderr, "make_dv_clip: cannot write %s\n", out_path);
    return 1;
  }
  fprintf(stderr, "make_dv_clip: %s: %zu tracks%s%s, %lld video frames, %lld ms, %zu clusters\n", out_path,
          track_of.size(), o.pgs ? " + PGS" : "", cover.empty() ? "" : " + cover", static_cast<long long>(frame),
          static_cast<long long>(end_ms), clusters.size());
  return 0;
}
