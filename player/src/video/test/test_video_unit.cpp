// SPDX-License-Identifier: GPL-2.0-or-later
//
// Unit tests of the pure parts of src/video and src/display: Annex B
// conversion (NAL 62/63 kept, layer > 0 dropped, HDR10+ SEI removal), the
// AV1, MPEG-2 and VC-1 wrappers, the RPU el_type (FEL vs MEL), the SPS VUI,
// the mode choice (23.976 vs 24, 1080p sources, multiples) and the window.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "bitwriter.h"
#include "check.h"
#include "display_policy.h"
#include "dovi_rpu.h"
#include "hevc_sps.h"

using namespace maml;

namespace {

Bytes nal(int type, int layer, std::initializer_list<uint8_t> body)
{
  Bytes n = {static_cast<uint8_t>((type << 1) | (layer >> 5)), static_cast<uint8_t>(((layer & 31) << 3) | 1)};
  n.insert(n.end(), body.begin(), body.end());
  return n;
}

void put_len(Bytes *out, const Bytes &n, int len_size = 4)
{
  for (int i = len_size - 1; i >= 0; i--)
    out->push_back(static_cast<uint8_t>(n.size() >> (8 * i)));
  out->insert(out->end(), n.begin(), n.end());
}

bool contains(const Bytes &hay, const Bytes &needle)
{
  return std::search(hay.begin(), hay.end(), needle.begin(), needle.end()) != hay.end();
}

std::vector<DrmMode> box_modes()
{
  // disp_cap of the box (measured)
  std::vector<DrmMode> v;
  for (const char *n : {"2160p60hz", "2160p50hz", "smpte60hz", "smpte50hz", "1080p60hz", "1080p50hz", "720p60hz",
                        "720p50hz", "1080i60hz", "1080i50hz", "480p60hz", "576p50hz", "1080p24hz", "1080p25hz",
                        "1080p30hz", "2160p24hz", "2160p25hz", "2160p30hz", "smpte24hz", "smpte25hz", "smpte30hz"}) {
    DrmMode m;
    if (parse_mode_name(n, &m))
      v.push_back(m);
  }
  return v;
}

}  // namespace

TEST(hevc_au_keeps_rpu_and_el_drops_layer1)
{
  Bytes au;
  put_len(&au, nal(35, 0, {0x50}));         // AUD
  put_len(&au, nal(1, 0, {0xaa, 0xbb}));    // slice
  put_len(&au, nal(1, 1, {0xcc}));          // a layer 1 slice (MV-HEVC style): dropped
  put_len(&au, nal(63, 0, {0x01, 0x02}));   // EL
  put_len(&au, nal(62, 0, {0x19, 0x08}));   // RPU
  Bytes out, rpu;
  HevcAuStats st;
  CHECK(hevc_au_to_annexb(au.data(), au.size(), 4, HevcAuOptions(), &out, &st, &rpu));
  CHECK_EQ(st.rpu, 1);
  CHECK_EQ(st.el, 1);
  CHECK_EQ(st.layer_dropped, 1);
  Bytes expect = {0, 0, 0, 1, 70, 1, 0x50,           // first NAL: 4-byte start code
                  0, 0, 1, 2, 1, 0xaa, 0xbb,          // slice
                  0, 0, 1, 126, 1, 0x01, 0x02,        // EL kept, 3-byte
                  0, 0, 0, 1, 124, 1, 0x19, 0x08};    // RPU kept, 4-byte
  CHECK(out == expect);
  CHECK(rpu == nal(62, 0, {0x19, 0x08}));

  HevcAuOptions off;
  off.remove_dovi = true;
  CHECK(hevc_au_to_annexb(au.data(), au.size(), 4, off, &out, &st, nullptr));
  CHECK(!contains(out, {0, 0, 1, 126}));
  CHECK(!contains(out, {0, 0, 1, 124}));
  CHECK_EQ(st.dovi_removed, 2);
}

TEST(hevc_hvcc_to_annexb)
{
  // hvcC: 22 bytes of profile data, lengthSizeMinusOne 3, three arrays
  Bytes ed(21, 0);
  ed[0] = 1;
  ed.push_back(0xff);  // ... lengthSizeMinusOne = 3
  ed.push_back(4);     // arrays
  auto arr = [&](int type, const Bytes &n) {
    ed.push_back(static_cast<uint8_t>(0x80 | type));
    ed.push_back(0);
    ed.push_back(1);
    ed.push_back(0);
    ed.push_back(static_cast<uint8_t>(n.size()));
    ed.insert(ed.end(), n.begin(), n.end());
  };
  arr(32, nal(32, 0, {0x0c}));
  arr(33, nal(33, 0, {0x01, 0x60}));
  arr(33, nal(33, 1, {0x02}));  // the EL's SPS (layer 1): dropped
  arr(34, nal(34, 0, {0xc1}));
  Bytes out, sps;
  int ls = 0;
  CHECK(hevc_extradata_to_annexb(ed.data(), ed.size(), &out, &ls, &sps));
  CHECK_EQ(ls, 4);
  Bytes expect = {0, 0, 0, 1, 64, 1, 0x0c, 0, 0, 0, 1, 66, 1, 0x01, 0x60, 0, 0, 0, 1, 68, 1, 0xc1};
  CHECK(out == expect);
  CHECK(sps == nal(33, 0, {0x01, 0x60}));
}

TEST(hdr10plus_sei_removed_other_sei_kept)
{
  // SEI prefix with two messages: mastering display (137, 24 bytes) and
  // HDR10+ (T.35 b5 003c 0001 04 ...)
  Bytes rbsp = {78, 1};
  rbsp.push_back(137);
  rbsp.push_back(24);
  for (int i = 0; i < 24; i++)
    rbsp.push_back(static_cast<uint8_t>(i + 1));
  rbsp.push_back(4);
  rbsp.push_back(9);
  for (uint8_t b : {0xb5, 0x00, 0x3c, 0x00, 0x01, 0x04, 0x01, 0x40, 0x00})
    rbsp.push_back(b);
  rbsp.push_back(0x80);
  Bytes sei = rbsp_to_nal(rbsp.data(), rbsp.size());
  CHECK(hevc_sei_has_hdr10plus(sei.data(), sei.size()));
  Bytes left = hevc_sei_without_hdr10plus(sei.data(), sei.size());
  CHECK(!left.empty());
  CHECK(!hevc_sei_has_hdr10plus(left.data(), left.size()));
  Bytes rl = nal_to_rbsp(left.data(), left.size());
  CHECK_EQ(rl.size(), static_cast<size_t>(2 + 2 + 24 + 1));
  CHECK_EQ(static_cast<int>(rl[2]), 137);

  Bytes au;
  put_len(&au, sei);
  put_len(&au, nal(1, 0, {0xaa}));
  Bytes out;
  HevcAuStats st;
  HevcAuOptions o;
  o.remove_hdr10plus = true;
  CHECK(hevc_au_to_annexb(au.data(), au.size(), 4, o, &out, &st, nullptr));
  CHECK_EQ(st.hdr10plus_sei, 1);
  CHECK_EQ(st.hdr10plus_removed, 1);
  CHECK(!contains(out, {0xb5, 0x00, 0x3c}));
}

TEST(annexb_input_copied)
{
  Bytes in = {0, 0, 0, 1, 64, 1, 0x0c, 0, 0, 1, 2, 1, 0xaa, 0, 0, 1, 124, 1, 0x19};
  Bytes out, rpu;
  HevcAuStats st;
  CHECK(hevc_au_to_annexb(in.data(), in.size(), 0, HevcAuOptions(), &out, &st, &rpu));
  CHECK(out == in);
  CHECK_EQ(st.rpu, 1);
  CHECK(rpu == Bytes({124, 1, 0x19}));
}

TEST(avc_avcc_to_annexb)
{
  Bytes ed = {1, 0x64, 0, 0x28, 0xff, 0xe1, 0, 3, 0x67, 0x64, 0x00, 1, 0, 2, 0x68, 0xee};
  Bytes out;
  int ls = 0;
  CHECK(avc_extradata_to_annexb(ed.data(), ed.size(), &out, &ls));
  CHECK_EQ(ls, 4);
  CHECK(out == Bytes({0, 0, 0, 1, 0x67, 0x64, 0x00, 0, 0, 0, 1, 0x68, 0xee}));
  Bytes au;
  put_len(&au, {0x09, 0xf0});
  put_len(&au, {0x65, 0x88});
  CHECK(avc_au_to_annexb(au.data(), au.size(), 4, &out));
  CHECK(out == Bytes({0, 0, 0, 1, 0x09, 0xf0, 0, 0, 1, 0x65, 0x88}));
}

TEST(av1_obu_amlogic_header)
{
  // temporal delimiter (size 0) and a frame OBU of 5 payload bytes
  Bytes tu = {0x12, 0x00, 0x32, 0x05, 1, 2, 3, 4, 5};
  Bytes out;
  CHECK(av1_frame_to_aml(tu.data(), tu.size(), &out));
  CHECK_EQ(out.size(), static_cast<size_t>(20 + 2 + 20 + 7));
  // first OBU: 2 bytes, obu_size = 6, total = 10
  Bytes h1 = {0, 0, 0, 10, 0xff, 0xff, 0xff, 0xf5, 0, 0, 0, 1, 'A', 'M', 'L', 'V', 0x86, 0x80, 0x80, 0x00};
  CHECK(Bytes(out.begin(), out.begin() + 20) == h1);
  CHECK_EQ(static_cast<int>(out[20]), 0x12);
  // second: 7 bytes, obu_size 11, total 15
  CHECK_EQ(static_cast<int>(out[22 + 3]), 15);
  CHECK_EQ(static_cast<int>(out[22 + 16]), 0x8b);
  Bytes bad = {0x32, 0x09, 1};
  CHECK(!av1_frame_to_aml(bad.data(), bad.size(), &out));
}

TEST(mpeg2_and_vc1_framing)
{
  Bytes f = {0, 0, 1, 0xb3, 9};
  Bytes out;
  mpeg12_frame_to_aml(f.data(), f.size(), &out);
  CHECK(out == Bytes({0, 0, 1, 0xb3, 9, 0, 0, 1, 0}));
  Bytes ed = {0x29, 0, 0, 1, 0x0f, 0xdb};
  Bytes h = vc1_header(Vc1Kind::Advanced, ed.data(), ed.size(), 1920, 1080);
  CHECK(h == Bytes({0, 0, 1, 0x0f, 0xdb}));
  Bytes frame = {0x12, 0x34};
  vc1_frame_to_aml(Vc1Kind::Advanced, ed.data(), ed.size(), 1920, 1080, true, frame.data(), frame.size(), &out);
  CHECK(out == Bytes({0, 0, 1, 0x0d, 0x12, 0x34}));
  Bytes withsc = {0, 0, 1, 0x0d, 0x55};
  vc1_frame_to_aml(Vc1Kind::Advanced, ed.data(), ed.size(), 1920, 1080, true, withsc.data(), withsc.size(), &out);
  CHECK(out == withsc);
  Bytes wmv3ed = {0x4e, 0x29, 0x1a, 0x01};
  vc1_frame_to_aml(Vc1Kind::Simple, wmv3ed.data(), wmv3ed.size(), 720, 480, true, frame.data(), frame.size(), &out);
  CHECK_EQ(out.size(), static_cast<size_t>(26 + 4 + 22 + 2));
  CHECK_EQ(static_cast<int>(out[3]), 0x10);
  CHECK_EQ(static_cast<int>(out[30 + 3]), 0x0d);
  vc1_frame_to_aml(Vc1Kind::Simple, wmv3ed.data(), wmv3ed.size(), 720, 480, false, frame.data(), frame.size(), &out);
  CHECK_EQ(out.size(), static_cast<size_t>(22 + 2));
}

TEST(rbsp_round_trip)
{
  Bytes r = {0, 0, 0, 0, 1, 0, 0, 2, 0, 0, 3, 5};
  Bytes n = rbsp_to_nal(r.data(), r.size());
  CHECK(n == Bytes({0, 0, 3, 0, 0, 3, 1, 0, 0, 3, 2, 0, 0, 3, 3, 5}));
  CHECK(nal_to_rbsp(n.data(), n.size()) == r);
}

TEST(rpu_fel_mel_p81_p5)
{
  Bytes fel = test::make_rpu_nal(test::rpu_p7_fel());
  DoviRpuInfo f = parse_dovi_rpu(fel.data(), fel.size());
  CHECK(f.valid);
  CHECK_EQ(std::string(dovi_el_type_name(f.el_type)), std::string("FEL"));
  CHECK_EQ(f.profile_guess, 7);
  CHECK_EQ(f.bl_bit_depth, 10);
  CHECK_EQ(f.vdr_bit_depth, 12);
  CHECK_EQ(static_cast<int>(f.nlq_offset[0]), 512);

  Bytes mel = test::make_rpu_nal(test::rpu_p7_mel());
  DoviRpuInfo m = parse_dovi_rpu(mel.data(), mel.size());
  CHECK(m.valid);
  CHECK_EQ(std::string(dovi_el_type_name(m.el_type)), std::string("MEL"));
  CHECK_EQ(m.profile_guess, 7);
  CHECK(m.vdr_in_max[2] == 1.0);
  // the MEL RPU is full of zero runs: emulation prevention bytes in the NAL
  CHECK(contains(mel, {0, 0, 3}));

  Bytes p81 = test::make_rpu_nal(test::rpu_p81());
  DoviRpuInfo e = parse_dovi_rpu(p81.data(), p81.size());
  CHECK(e.valid);
  CHECK_EQ(std::string(dovi_el_type_name(e.el_type)), std::string("none"));
  CHECK_EQ(e.profile_guess, 8);

  Bytes p5 = test::make_rpu_nal(test::rpu_p5());
  DoviRpuInfo q = parse_dovi_rpu(p5.data(), p5.size());
  CHECK(q.valid);
  CHECK_EQ(q.profile_guess, 5);

  // a FEL that differs from MEL in one component only is FEL
  test::RpuSpec one = test::rpu_p7_mel();
  one.threshold_frac[2] = 1;
  Bytes o = test::make_rpu_nal(one);
  CHECK_EQ(std::string(dovi_el_type_name(parse_dovi_rpu(o.data(), o.size()).el_type)), std::string("FEL"));

  // make_dv_clip's placeholder RPU is not parseable: the caller falls back
  Bytes ph = {124, 1, 0x19, 'M', 'A', 'M', 'L', 0, 0, 0, 0, 0x80};
  DoviRpuInfo p = parse_dovi_rpu(ph.data(), ph.size());
  CHECK(!p.valid);
  CHECK(p.el_type == DoviElType::Unknown);
}

TEST(sps_vui_of_real_stream)
{
  const char *dir = getenv("MAML_TEST_MEDIA_DIR");
  std::string path = std::string(dir && *dir ? dir : "/out/media/video") + "/hevc_main10.hevc";
  FILE *f = fopen(path.c_str(), "rb");
  if (!f) {
    fprintf(stderr, "skip: %s not found\n", path.c_str());
    return;
  }
  Bytes data(1 << 20);
  size_t n = fread(data.data(), 1, data.size(), f);
  fclose(f);
  data.resize(n);
  std::vector<NalRef> nals;
  CHECK(split_nals(data.data(), data.size(), 0, &nals));
  bool found = false;
  for (const NalRef &r : nals) {
    if (hevc_nal_type(r.data) != 33)
      continue;
    HevcSpsInfo s = parse_hevc_sps(r.data, r.size);
    CHECK(s.valid);
    CHECK_EQ(s.width, 1920);
    CHECK_EQ(s.height, 1088);  // coded size; the conformance window crops 8 lines
    CHECK_EQ(s.bit_depth, 10);
    CHECK(s.colour_description);
    CHECK_EQ(s.transfer, 16);         // PQ (make_media.sh: -color_trc smpte2084)
    CHECK_EQ(s.colour_primaries, 9);  // BT.2020
    found = true;
    break;
  }
  CHECK(found);
}

TEST(mode_choice_exact_rate)
{
  auto modes = box_modes();
  ModeChoice c = choose_mode(24000.0 / 1001, true, "2160p60hz", 0, "2160p60hz", modes);
  CHECK(c.change);
  CHECK_EQ(c.name, std::string("2160p24hz"));
  CHECK_EQ(c.frac, 1);
  CHECK(std::fabs(c.refresh_hz - 23.976) < 0.001);

  c = choose_mode(24.0, true, "2160p60hz", 0, "2160p60hz", modes);
  CHECK_EQ(c.name, std::string("2160p24hz"));
  CHECK_EQ(c.frac, 0);

  // already in 2160p24hz frac 1: a 24.000 title still changes (frac 0)
  c = choose_mode(24.0, false, "2160p24hz", 1, "2160p60hz", modes);
  CHECK(c.change);
  CHECK_EQ(c.frac, 0);

  c = choose_mode(25.0, false, "2160p60hz", 0, "2160p60hz", modes);
  CHECK_EQ(c.name, std::string("2160p25hz"));
  c = choose_mode(30000.0 / 1001, false, "2160p60hz", 0, "2160p60hz", modes);
  CHECK_EQ(c.name, std::string("2160p30hz"));
  CHECK_EQ(c.frac, 1);
  c = choose_mode(60000.0 / 1001, false, "2160p60hz", 0, "2160p60hz", modes);
  CHECK_EQ(c.name, std::string("2160p60hz"));
  CHECK_EQ(c.frac, 1);
  CHECK(c.change);
  c = choose_mode(50.0, false, "2160p60hz", 0, "2160p60hz", modes);
  CHECK_EQ(c.name, std::string("2160p50hz"));
  // unknown rate: no change
  c = choose_mode(0, false, "2160p60hz", 0, "2160p60hz", modes);
  CHECK(!c.change);
}

TEST(mode_choice_1080p_source_and_multiples)
{
  // the output stays 2160p for a 1080p source (the choice does not look at
  // the source size at all)
  auto modes = box_modes();
  ModeChoice c = choose_mode(24000.0 / 1001, false, "2160p60hz", 0, "2160p60hz", modes);
  CHECK_EQ(c.name, std::string("2160p24hz"));
  // a connector without 2160p24: SDR takes the multiple, DV keeps the mode
  std::vector<DrmMode> few;
  for (const DrmMode &m : modes)
    if (m.name != "2160p24hz")
      few.push_back(m);
  c = choose_mode(24.0, false, "2160p60hz", 0, "2160p60hz", few);
  CHECK(!c.change);  // 48 is not offered and 72 is above 60
  c = choose_mode(25.0, false, "2160p60hz", 0, "2160p60hz", few);
  CHECK_EQ(c.name, std::string("2160p25hz"));
  std::vector<DrmMode> no25;
  for (const DrmMode &m : modes)
    if (m.name != "2160p25hz")
      no25.push_back(m);
  c = choose_mode(25.0, false, "2160p60hz", 0, "2160p60hz", no25);
  CHECK_EQ(c.name, std::string("2160p50hz"));
  c = choose_mode(25.0, true, "2160p60hz", 0, "2160p60hz", no25);
  CHECK(!c.change);
}

TEST(axis_keeps_source_aspect)
{
  // Measured: an HDR10 title of 3840x1604 full screen
  CHECK_EQ(fit_axis(0, 0, 3840, 2160, display_aspect(3840, 1604, AVRational{1, 1})), std::string("0 278 3839 1881"));
  CHECK_EQ(fit_axis(0, 0, 3840, 2160, display_aspect(3840, 2160, AVRational{0, 1})), std::string("0 0 3839 2159"));
  // 4:3 in 16:9: pillarbox
  CHECK_EQ(fit_axis(0, 0, 3840, 2160, display_aspect(720, 480, AVRational{8, 9})), std::string("480 0 3359 2159"));
  // a 16:9 window of the UI
  CHECK_EQ(fit_axis(2400, 200, 1280, 720, 16.0 / 9), std::string("2400 200 3679 919"));
  // a 2.39:1 title in that window: letterboxed inside it
  CHECK_EQ(fit_axis(2400, 200, 1280, 720, 3840.0 / 1604), std::string("2400 292 3679 826"));
}

TEST(mode_names)
{
  DrmMode m;
  CHECK(parse_mode_name("2160p24hz", &m));
  CHECK_EQ(m.width, 3840);
  CHECK_EQ(m.refresh, 24);
  CHECK(parse_mode_name("smpte24hz", &m));
  CHECK_EQ(m.width, 4096);
  CHECK(parse_mode_name("1080i50hz", &m));
  CHECK(m.interlaced);
  CHECK(parse_mode_name("1920x1080p120hz", &m));
  CHECK_EQ(m.refresh, 120);
  CHECK(std::fabs(mode_refresh_hz("2160p24hz", 1) - 23.976) < 0.001);
}

CHECK_MAIN()
