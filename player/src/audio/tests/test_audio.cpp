// SPDX-License-Identifier: GPL-2.0-or-later
//
// Tests, in the build container on the fake hardware layer:
//   - the route per format against measurements on the box (device, channels,
//     rate, HDMITX source, codec enum, LPCM volume), and the mixer put back;
//   - IEC 61937 output bit-exact against libavformat's spdif muxer for
//     TrueHD (MAT), DTS-HD MA (type IV at 768 kHz), DTS-HD HRA, DTS, E-AC-3
//     and AC-3, through the whole path (queue, output thread, ALSA writes);
//   - PCM decode and channel mapping into the box's TDM-B channel maps;
//   - the audio clock against the fake sink's own timeline, with a sink
//     delay, through pause, flush and a timestamp hole;
//   - the real ALSA code path on alsa-lib's file plugin.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "audio_route.h"
#include "audio_test_util.h"
#include "check.h"
#include "hw.h"
#include "json.h"
#include "mixer.h"
#include "pcm_sink.h"

namespace check {
inline std::string describe(const std::vector<long> &a, const std::vector<long> &b)
{
  auto str = [](const std::vector<long> &v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); i++)
      s += (i ? "," : "") + std::to_string(v[i]);
    return s + "]";
  };
  return str(a) + " vs " + str(b);
}
}  // namespace check

using namespace maml;
using namespace maml::audio;
using namespace testutil;

namespace {

FILE *g_evidence = nullptr;

void evidence(const JsonObject &o)
{
  std::string s = o.str();
  fprintf(stderr, "EVIDENCE %s\n", s.c_str());
  if (g_evidence) {
    fprintf(g_evidence, "%s\n", s.c_str());
    fflush(g_evidence);
  }
}

bool have(const std::string &clip)
{
  if (exists(media_dir() + "/" + clip))
    return true;
  fprintf(stderr, "SKIP: %s/%s missing (run make_audio_media.sh)\n", media_dir().c_str(), clip.c_str());
  return false;
}

AVCodecParameters *make_par(AVCodecID id, int profile, int rate, int channels)
{
  AVCodecParameters *p = avcodec_parameters_alloc();
  p->codec_type = AVMEDIA_TYPE_AUDIO;
  p->codec_id = id;
  p->profile = profile;
  p->sample_rate = rate;
  av_channel_layout_default(&p->ch_layout, channels);
  return p;
}

}  // namespace

// ---------------------------------------------------------------- routes

TEST(sink_caps_limit_the_formats)
{
  const std::string receiver =
      "CodingType MaxChannels SamplingFreq SampleSize\n"
      "PCM, 2 ch, 32/44.1/48 kHz, 16/20/24 bit\nPCM, 8 ch, 32/44.1/48/192 kHz, 16/20/24 bit\n"
      "AC-3, 6 ch, 32/44.1/48 kHz, MaxBitRate 640kHz\nDTS, 8 ch, 44.1/48 kHz, MaxBitRate 1536kHz\n"
      "Dolby_Digital+/ATMOS, 8 ch, 44.1/48 kHz, DepValue 0x3\nDTS-HD, 8 ch, 44.1/48/192 kHz, DepValue 0x3\n"
      "MAT, 8 ch, 44.1/48/192 kHz, DepValue 0x3\nDolby Vendor Specific:\n  Ver:1.0,\n";
  SinkCaps s = parse_aud_cap(receiver);
  CHECK(s.known && s.formats.ac3 && s.formats.eac3 && s.formats.truehd && s.formats.dts && s.formats.dtshd);
  CHECK_EQ(s.pcm_channels, 8);
  // A TV with its own speakers: stereo, Dolby Digital and Dolby Digital Plus.
  s = parse_aud_cap("CodingType MaxChannels SamplingFreq SampleSize\nPCM, 2 ch, 32/44.1/48 kHz, 16 bit\n"
                    "AC-3, 6 ch, 48 kHz, MaxBitRate 640kHz\nDolby_Digital+/ATMOS, 8 ch, 48 kHz, DepValue 0x1\n");
  CHECK(s.known && s.formats.ac3 && s.formats.eac3 && !s.formats.truehd && !s.formats.dts && !s.formats.dtshd);
  CHECK_EQ(s.pcm_channels, 2);
  AVCodecParameters *p = make_par(AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN, 48000, 8);
  CHECK(!choose_route(p, allowed_formats(PassthroughCaps(), s)).passthrough);
  CHECK_EQ(plan_channels(p->ch_layout, maps_for_sink(box_tdm_b_chmaps(), s)).sink_channels, 2);
  avcodec_parameters_free(&p);
  // A format turned off in the settings stays off.
  CHECK(!allowed_formats(no_passthrough(), parse_aud_cap(receiver)).ac3);
  // Nothing connected: nothing is ruled out.
  s = parse_aud_cap("CodingType MaxChannels SamplingFreq SampleSize\n");
  CHECK(!s.known && allowed_formats(PassthroughCaps(), s).truehd);
  CHECK_EQ(maps_for_sink(box_tdm_b_chmaps(), s).size(), box_tdm_b_chmaps().size());
}

TEST(route_table_matches_the_box)
{
  PassthroughCaps all;
  struct Case {
    AVCodecID id;
    int profile, rate;
    const char *format, *device, *source;
    AmlCodec codec;
    int ch, out_rate, dtshd;
  } cases[] = {
      {AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN, 48000, "truehd", kDevSurround71, "Tdm_B", AmlCodec::TrueHd, 8, 192000, 0},
      {AV_CODEC_ID_TRUEHD, AV_PROFILE_UNKNOWN, 44100, "truehd", kDevSurround71, "Tdm_B", AmlCodec::TrueHd, 8, 176400, 0},
      {AV_CODEC_ID_DTS, AV_PROFILE_DTS_HD_MA, 48000, "dtshd-ma", kDevSurround71, "Tdm_B", AmlCodec::DtsHdMa, 8, 192000, 768000},
      {AV_CODEC_ID_DTS, AV_PROFILE_DTS_HD_MA_X, 48000, "dtshd-ma", kDevSurround71, "Tdm_B", AmlCodec::DtsHdMa, 8, 192000, 768000},
      {AV_CODEC_ID_DTS, AV_PROFILE_DTS_HD_HRA, 48000, "dtshd-hra", kDevHdmi, "Spdif_b", AmlCodec::DtsHd, 2, 192000, 192000},
      {AV_CODEC_ID_DTS, AV_PROFILE_DTS, 48000, "dts", kDevHdmi, "Spdif_b", AmlCodec::Dts, 2, 48000, 0},
      {AV_CODEC_ID_EAC3, AV_PROFILE_UNKNOWN, 48000, "eac3", kDevHdmi, "Spdif_b", AmlCodec::DdPlus, 2, 192000, 0},
      {AV_CODEC_ID_AC3, AV_PROFILE_UNKNOWN, 48000, "ac3", kDevHdmi, "Spdif_b", AmlCodec::DolbyDigital, 2, 48000, 0},
  };
  for (const Case &c : cases) {
    AVCodecParameters *p = make_par(c.id, c.profile, c.rate, 6);
    Route r = choose_route(p, all);
    CHECK(r.passthrough);
    CHECK_EQ(r.format, std::string(c.format));
    CHECK_EQ(r.device, std::string(c.device));
    CHECK_EQ(r.source, std::string(c.source));
    CHECK_EQ(static_cast<int>(r.codec), static_cast<int>(c.codec));
    CHECK_EQ(r.channels, c.ch);
    CHECK_EQ(r.rate, c.out_rate);
    CHECK_EQ(r.dtshd_rate, c.dtshd);
    CHECK_EQ(r.aes, r.device == kDevHdmi);
    avcodec_parameters_free(&p);
  }
  // Caps off: DTS-HD MA with only core passthrough goes out as DTS core;
  // everything off decodes.
  PassthroughCaps core_only;
  core_only.dtshd = false;
  AVCodecParameters *p = make_par(AV_CODEC_ID_DTS, AV_PROFILE_DTS_HD_MA, 48000, 6);
  Route r = choose_route(p, core_only);
  CHECK_EQ(r.format, std::string("dts"));
  CHECK_EQ(r.device, std::string(kDevHdmi));
  r = choose_route(p, no_passthrough());
  CHECK(!r.passthrough);
  CHECK_EQ(r.device, std::string(kDevSurround71));
  CHECK_EQ(static_cast<int>(r.codec), static_cast<int>(AmlCodec::MultiChannelLpcm));
  CHECK_EQ(r.source, std::string("Tdm_B"));
  avcodec_parameters_free(&p);
  p = make_par(AV_CODEC_ID_AAC, AV_PROFILE_UNKNOWN, 48000, 2);
  r = choose_route(p, PassthroughCaps());
  CHECK(!r.passthrough);
  CHECK_EQ(static_cast<int>(r.codec), static_cast<int>(AmlCodec::StereoPcm));
  CHECK_EQ(r.source, std::string("Spdif_b"));
  avcodec_parameters_free(&p);
  // AES string as it was opened on the box.
  Route e;
  e.passthrough = true;
  e.channels = 2;
  e.rate = 192000;
  CHECK_EQ(aes_suffix(e), std::string(",AES0=0x06,AES1=0x82,AES2=0x00,AES3=0x0e"));
}

// ---------------------------------------------------------------- channel plans

static std::string slots_of(const ChannelPlan &p)
{
  // "FL:0 FR:1 ..." in mix order
  std::string s;
  for (size_t i = 0; i < p.slot_of.size(); i++) {
    char n[16];
    av_channel_name(n, sizeof(n), av_channel_layout_channel_from_index(&p.mix_layout, static_cast<unsigned>(i)));
    s += (i ? " " : "") + std::string(n) + ":" + std::to_string(p.slot_of[i]);
  }
  return s;
}

TEST(channel_plans_on_tdm_b_maps)
{
  auto maps = box_tdm_b_chmaps();
  struct Case {
    AVChannelLayout layout;
    int sink;
    const char *slots;
    bool rematrix;
  } cases[] = {
      // sink order FL FR LFE FC RL RR RLC RRC
      {AV_CHANNEL_LAYOUT_7POINT1, 8, "FL:0 FR:1 FC:3 LFE:2 BL:6 BR:7 SL:4 SR:5", false},
      {AV_CHANNEL_LAYOUT_5POINT1, 6, "FL:0 FR:1 FC:3 LFE:2 SL:4 SR:5", false},       // 5.1(side)
      {AV_CHANNEL_LAYOUT_5POINT1_BACK, 6, "FL:0 FR:1 FC:3 LFE:2 BL:4 BR:5", false},  // 5.1
      {AV_CHANNEL_LAYOUT_STEREO, 2, "FL:0 FR:1", false},
      {AV_CHANNEL_LAYOUT_MONO, 2, "FL:0 FR:1", true},
      {AV_CHANNEL_LAYOUT_2POINT1, 4, "FL:0 FR:1 LFE:2", false},
      {AV_CHANNEL_LAYOUT_QUAD, 6, "FL:0 FR:1 BL:4 BR:5", false},
      {AV_CHANNEL_LAYOUT_SURROUND, 4, "FL:0 FR:1 FC:3", false},
      {AV_CHANNEL_LAYOUT_7POINT1_WIDE_BACK, 8, "FL:0 FR:1 FC:3 LFE:2 BL:6 BR:7 SL:4 SR:5", true},
  };
  for (const Case &c : cases) {
    ChannelPlan p = plan_channels(c.layout, maps);
    char name[64];
    av_channel_layout_describe(&c.layout, name, sizeof(name));
    fprintf(stderr, "  %-14s -> %s\n", name, p.describe().c_str());
    CHECK_EQ(p.sink_channels, c.sink);
    CHECK_EQ(slots_of(p), std::string(c.slots));
    CHECK_EQ(p.rematrix, c.rematrix);
  }
}

// ---------------------------------------------------------------- passthrough bit-exact

struct PtCase {
  const char *clip;
  int profile_override;  // AV_PROFILE_UNKNOWN: as the clip says
  const char *format;
  const char *device;
  const char *source;
  int codec_enum;
  int channels, rate;
  int dtshd_rate;
  int iec_type;  // IEC 61937 Pc data type of the first burst (low 7 bits)
};

static void run_passthrough(const PtCase &c)
{
  if (!have(c.clip))
    return;
  Clip clip;
  CHECK(clip.open(media_dir() + "/" + c.clip));
  if (clip.packets.empty())
    return;
  if (c.profile_override != AV_PROFILE_UNKNOWN)
    clip.par->profile = c.profile_override;
  std::string dir = out_dir() + "/pt-" + c.clip;
  mkdirs(dir);
  clean_dir(dir);
  setenv("MAML_FAKE_ALSA_DIR", dir.c_str(), 1);
  setenv("MAML_FAKE_ALSA_PPM", "7000000", 1);  // the fake sink plays 8x faster than real time
  setenv("MAML_FAKE_ALSA_DELAY_MS", "0", 1);
  fake_mixer_reset();

  Hooks hooks;
  ModuleContext ctx;
  ctx.hooks = &hooks;
  auto a = create_audio_out();
  int r = a->open(params_for(clip, PassthroughCaps()), ctx);
  CHECK_EQ(r, kOk);
  if (r != kOk)
    return;
  AudioOutInfo info = a->info();
  CHECK(info.passthrough);
  CHECK_EQ(info.format, std::string(c.format));
  CHECK_EQ(info.channels, c.channels);
  CHECK_EQ(info.rate, c.rate);
  CHECK(info.device.rfind(c.device, 0) == 0);
  // Mixer routing written before the open, as read on the box.
  std::vector<long> src = fake_mixer_values(kCtlSourceSelect);
  const char *items[] = {"Spdif", "Spdif_b", "Tdm_A", "Tdm_B", "Tdm_C"};
  CHECK(!src.empty() && std::string(items[src[0]]) == c.source);
  CHECK_EQ(fake_mixer_values(kCtlSpdifBFormat), std::vector<long>{c.codec_enum});
  CHECK_EQ(fake_mixer_values(kCtlI2sFormat), std::vector<long>{c.codec_enum});
  CHECK_EQ(fake_mixer_values(kCtlSpdifFormat), std::vector<long>{c.codec_enum});
  CHECK_EQ(fake_mixer_values(kCtlLpcmVolume), (std::vector<long>{255, 255}));
  CHECK_EQ(hooks.get("passthrough"), std::string("true"));
  CHECK_EQ(hooks.get("audio_format"), "\"" + std::string(c.format) + "-passthrough\"");

  a->pause(false);
  int errors = feed(*a, clip, 0, clip.packets.size());
  a->write_eos();
  for (int i = 0; i < 2000 && !a->drained(); i++)
    sleep_ms(5);
  CHECK(a->drained());
  info = a->info();
  CHECK_EQ(errors, 0);
  CHECK_EQ(info.underruns, static_cast<uint64_t>(0));
  a->close();
  // Mixer put back.
  CHECK_EQ(fake_mixer_values(kCtlSourceSelect), std::vector<long>{1});
  CHECK_EQ(fake_mixer_values(kCtlSpdifBFormat), std::vector<long>{0});
  CHECK_EQ(fake_mixer_values(kCtlI2sFormat), std::vector<long>{0});
  CHECK_EQ(fake_mixer_values(kCtlSpdifFormat), std::vector<long>{0});

  std::vector<uint8_t> got = read_file(newest_raw(dir));
  std::vector<uint8_t> ref = spdif_reference(clip, c.dtshd_rate);
  bool exact = !ref.empty() && got == ref;
  CHECK(!ref.empty());
  CHECK_EQ(got.size(), ref.size());
  CHECK(exact);
  // The first burst: Pa Pb = F872 4E1F as LE words, Pc type.
  int type = got.size() >= 6 ? (got[4] & 0x7f) : -1;
  CHECK(got.size() >= 8 && got[0] == 0x72 && got[1] == 0xF8 && got[2] == 0x1F && got[3] == 0x4E);
  CHECK_EQ(type, c.iec_type);
  // The container's libavformat 61 (ffmpeg 7.1 CLI), for information.
  std::vector<uint8_t> ff = read_file(media_dir() + "/" + std::string(c.clip).substr(0, strlen(c.clip) - 4) + ".ffmpeg71.spdif");
  size_t frame = static_cast<size_t>(c.channels) * 2;
  evidence(JsonObject()
               .add("test", "iec61937_bit_exact").add("clip", c.clip).add("format", c.format)
               .add("device", info.device).add("channels", info.channels).add("rate", info.rate)
               .add("source", c.source).add("codec_enum", c.codec_enum).add("dtshd_rate", c.dtshd_rate)
               .add("packets", static_cast<int64_t>(clip.packets.size())).add("bytes", static_cast<int64_t>(got.size()))
               .add("seconds", static_cast<double>(got.size() / frame) / info.rate)
               .add("iec_type", type).add("bit_exact_vs_box_libavformat", exact)
               .add("identical_to_ffmpeg71_cli", !ff.empty() && ff == got)
               .add("underruns", static_cast<int64_t>(info.underruns)));
}

TEST(iec_truehd_51_mat_bit_exact)
{
  run_passthrough({"truehd_51.mkv", AV_PROFILE_UNKNOWN, "truehd", kDevSurround71, "Tdm_B", 7, 8, 192000, 0, 0x16});
}
TEST(iec_truehd_71_mat_bit_exact)
{
  run_passthrough({"truehd_71.mkv", AV_PROFILE_UNKNOWN, "truehd", kDevSurround71, "Tdm_B", 7, 8, 192000, 0, 0x16});
}
TEST(iec_truehd_441_at_1764_bit_exact)
{
  run_passthrough({"truehd_441.mkv", AV_PROFILE_UNKNOWN, "truehd", kDevSurround71, "Tdm_B", 7, 8, 176400, 0, 0x16});
}
TEST(iec_dtshd_ma_hbr_bit_exact)
{
  // The synthetic clip's EXSS carries no decodable XLL, so libavcodec
  // reports the core profile; the route is chosen by profile, set here as a
  // real title's probe gives it (BT-3.1-b checks that on the box).
  run_passthrough({"dtshd_ma.mkv", AV_PROFILE_DTS_HD_MA, "dtshd-ma", kDevSurround71, "Tdm_B", 8, 8, 192000, 768000, 0x11});
}
TEST(iec_dtshd_hra_bit_exact)
{
  run_passthrough({"dtshd_hra.mkv", AV_PROFILE_DTS_HD_HRA, "dtshd-hra", kDevHdmi, "Spdif_b", 5, 2, 192000, 192000, 0x11});
}
TEST(iec_dts_core_bit_exact)
{
  run_passthrough({"dts_51.mkv", AV_PROFILE_UNKNOWN, "dts", kDevHdmi, "Spdif_b", 3, 2, 48000, 0, 0x0B});
}
TEST(iec_eac3_bit_exact)
{
  run_passthrough({"eac3_51.mkv", AV_PROFILE_UNKNOWN, "eac3", kDevHdmi, "Spdif_b", 4, 2, 192000, 0, 0x15});
}
TEST(iec_ac3_bit_exact)
{
  run_passthrough({"ac3_51.mkv", AV_PROFILE_UNKNOWN, "ac3", kDevHdmi, "Spdif_b", 2, 2, 48000, 0, 0x01});
}

TEST(lpcm_volume_set_for_bitstream_and_put_back)
{
  if (!have("truehd_51.mkv"))
    return;
  setenv("MAML_FAKE_ALSA_DIR", (out_dir() + "/misc").c_str(), 1);
  mkdirs(out_dir() + "/misc");
  setenv("MAML_FAKE_LPCM_VOLUME", "200,200", 1);
  fake_mixer_reset();
  unsetenv("MAML_FAKE_LPCM_VOLUME");
  Clip clip;
  clip.open(media_dir() + "/truehd_51.mkv");
  Hooks hooks;
  ModuleContext ctx;
  ctx.hooks = &hooks;
  auto a = create_audio_out();
  CHECK_EQ(a->open(params_for(clip, PassthroughCaps()), ctx), kOk);
  CHECK_EQ(fake_mixer_values(kCtlLpcmVolume), (std::vector<long>{255, 255}));
  a->close();
  CHECK_EQ(fake_mixer_values(kCtlLpcmVolume), (std::vector<long>{200, 200}));
  fake_mixer_reset();
}

// ---------------------------------------------------------------- PCM decode and channel map

// Power of one frequency in one channel of interleaved 32-bit samples.
static double goertzel(const std::vector<int32_t> &s, int ch, int nch, int from, int n, double f, int rate)
{
  double w = 2 * M_PI * f / rate, cw = 2 * cos(w), s1 = 0, s2 = 0;
  for (int i = 0; i < n; i++) {
    double x = s[static_cast<size_t>(from + i) * nch + ch] / 8388608.0;
    double s0 = x + cw * s1 - s2;
    s2 = s1;
    s1 = s0;
  }
  return (s1 * s1 + s2 * s2 - cw * s1 * s2) / (static_cast<double>(n) * n);
}

struct PcmCase {
  const char *clip;
  int sink_channels;
  std::vector<int> freq_per_slot;  // 0 = silent
  const char *source;
  int codec_enum;
};

static void run_pcm(const PcmCase &c)
{
  if (!have(c.clip))
    return;
  Clip clip;
  CHECK(clip.open(media_dir() + "/" + c.clip));
  std::string dir = out_dir() + "/pcm-" + c.clip;
  mkdirs(dir);
  clean_dir(dir);
  setenv("MAML_FAKE_ALSA_DIR", dir.c_str(), 1);
  setenv("MAML_FAKE_ALSA_PPM", "7000000", 1);
  setenv("MAML_FAKE_ALSA_DELAY_MS", "0", 1);
  fake_mixer_reset();
  Hooks hooks;
  ModuleContext ctx;
  ctx.hooks = &hooks;
  auto a = create_audio_out();
  int r = a->open(params_for(clip, no_passthrough()), ctx);
  CHECK_EQ(r, kOk);
  if (r != kOk)
    return;
  AudioOutInfo info = a->info();
  CHECK(!info.passthrough);
  CHECK_EQ(info.channels, c.sink_channels);
  CHECK(info.device.rfind(kDevSurround71, 0) == 0);
  std::vector<long> src = fake_mixer_values(kCtlSourceSelect);
  const char *items[] = {"Spdif", "Spdif_b", "Tdm_A", "Tdm_B", "Tdm_C"};
  CHECK(!src.empty() && std::string(items[src[0]]) == c.source);
  CHECK_EQ(fake_mixer_values(kCtlI2sFormat), std::vector<long>{c.codec_enum});
  a->pause(false);
  feed(*a, clip, 0, clip.packets.size());
  a->write_eos();
  for (int i = 0; i < 2000 && !a->drained(); i++)
    sleep_ms(5);
  CHECK(a->drained());
  a->close();
  // The fake surround71 takes S24_LE (S32 refused, as the box's Kodi log
  // suggests): 4 bytes per sample, 24 bits.
  std::vector<uint8_t> raw = read_file(newest_raw(dir));
  int nch = info.channels;
  std::vector<int32_t> s(raw.size() / 4);
  memcpy(s.data(), raw.data(), s.size() * 4);
  int frames = static_cast<int>(s.size() / nch);
  int rate = info.rate;
  int from = rate / 2, n = std::min(rate, frames - from);
  CHECK(n > rate / 2);
  if (n <= 0)
    return;
  static const double cand[] = {440, 550, 660, 70, 880, 990, 1100, 1320};
  std::string seen;
  bool ok = true;
  for (int ch = 0; ch < nch; ch++) {
    double best = 0, total = 0;
    int best_f = 0;
    for (double f : cand) {
      double p = goertzel(s, ch, nch, from, n, f, rate);
      total += p;
      if (p > best) {
        best = p;
        best_f = static_cast<int>(f);
      }
    }
    int found = best > 1e-4 ? best_f : 0;
    seen += (ch ? " " : "") + std::to_string(found);
    int want = ch < static_cast<int>(c.freq_per_slot.size()) ? c.freq_per_slot[ch] : 0;
    if (found != want)
      ok = false;
    if (found && best < 0.8 * total)
      ok = false;  // another tone leaked into this slot
  }
  std::string want;
  for (size_t i = 0; i < c.freq_per_slot.size(); i++)
    want += (i ? " " : "") + std::to_string(c.freq_per_slot[i]);
  fprintf(stderr, "  %s: slots %s (want %s)\n", c.clip, seen.c_str(), want.c_str());
  CHECK(ok);
  evidence(JsonObject()
               .add("test", "pcm_channel_map").add("clip", c.clip)
               .add("codec", avcodec_get_name(clip.par->codec_id)).add("sink_channels", nch).add("rate", rate)
               .add("source", c.source).add("codec_enum", c.codec_enum).add("tone_hz_per_sink_slot", seen)
               .add("sink_order", nch == 8 ? "FL FR LFE FC RL RR RLC RRC" : nch == 6 ? "FL FR LFE FC RL RR"
                                          : nch == 4 ? "FL FR LFE FC" : "FL FR")
               .add("pass", ok));
}

// Tones: FL 440, FR 550, FC 660, LFE 70, BL 880, BR 990, SL 1100, SR 1320.
// Sink slots: FL FR LFE FC RL RR RLC RRC.
TEST(pcm_flac_71) { run_pcm({"flac_71.mkv", 8, {440, 550, 70, 660, 1100, 1320, 880, 990}, "Tdm_B", 6}); }
TEST(pcm_flac_51side) { run_pcm({"flac_51side.mkv", 6, {440, 550, 70, 660, 1100, 1320}, "Tdm_B", 6}); }
TEST(pcm_flac_51back) { run_pcm({"flac_51back.mkv", 6, {440, 550, 70, 660, 880, 990}, "Tdm_B", 6}); }
TEST(pcm_aac_51) { run_pcm({"aac_51.mkv", 6, {440, 550, 70, 660, 880, 990}, "Tdm_B", 6}); }
TEST(pcm_opus_51) { run_pcm({"opus_51.mkv", 6, {440, 550, 70, 660, 880, 990}, "Tdm_B", 6}); }
TEST(pcm_truehd_decoded) { run_pcm({"truehd_51.mkv", 6, {440, 550, 70, 660, 1100, 1320}, "Tdm_B", 6}); }
TEST(pcm_eac3_decoded) { run_pcm({"eac3_51.mkv", 6, {440, 550, 70, 660, 1100, 1320}, "Tdm_B", 6}); }
TEST(pcm_dts_decoded) { run_pcm({"dts_51.mkv", 6, {440, 550, 70, 660, 1100, 1320}, "Tdm_B", 6}); }
TEST(pcm_aac_mono) { run_pcm({"aac_mono.mkv", 2, {440, 440}, "Spdif_b", 0}); }
TEST(pcm_s24_stereo) { run_pcm({"pcm_s24_stereo.mkv", 2, {440, 550}, "Spdif_b", 0}); }
TEST(pcm_s16_21) { run_pcm({"pcm_s16_21.mkv", 4, {440, 550, 70, 0}, "Tdm_B", 6}); }

// ---------------------------------------------------------------- audio clock

// Samples clock() and compares it with when the fake sink plays that sample.
struct ClockErr {
  int n = 0;
  double max_abs_ms = 0, mean_ms = 0;
};

static ClockErr measure_clock(AudioOut &a, int64_t first_pts, int rate, int ms, int every_ms)
{
  ClockErr e;
  double sum = 0;
  for (int t = 0; t < ms; t += every_ms) {
    sleep_ms(every_ms);
    int64_t pts, mono;
    if (!a.clock(&pts, &mono))
      continue;
    int64_t frame = (pts - first_pts) * rate / 1000000;
    int64_t heard;
    if (!fake_sink_heard_at(frame, &heard))
      continue;
    double err = (heard - mono) / 1000.0;  // >0: the clock says too early
    sum += err;
    e.max_abs_ms = std::max(e.max_abs_ms, std::fabs(err));
    e.n++;
  }
  e.mean_ms = e.n ? sum / e.n : 0;
  return e;
}

static void run_clock(const char *clipname, bool passthrough, int delay_ms)
{
  if (!have(clipname))
    return;
  Clip clip;
  clip.open(media_dir() + "/" + clipname);
  std::string dir = out_dir() + "/clock";
  mkdirs(dir);
  clean_dir(dir);
  setenv("MAML_FAKE_ALSA_DIR", dir.c_str(), 1);
  setenv("MAML_FAKE_ALSA_PPM", "0", 1);
  setenv("MAML_FAKE_ALSA_DELAY_MS", std::to_string(delay_ms).c_str(), 1);
  fake_mixer_reset();
  Hooks hooks;
  ModuleContext ctx;
  ctx.hooks = &hooks;
  auto a = create_audio_out();
  CHECK_EQ(a->open(params_for(clip, passthrough ? PassthroughCaps() : no_passthrough()), ctx), kOk);
  int rate = a->info().rate;
  std::atomic<bool> stop{false};
  // Preroll while paused, as the core does: the clock is not valid yet.
  std::thread feeder([&] { feed(*a, clip, 0, clip.packets.size(), &stop); });
  sleep_ms(300);
  int64_t p0, m0;
  CHECK(!a->clock(&p0, &m0));
  CHECK(a->delay_us() >= 300000);
  int64_t first = clip.packets[0].pts_us;
  a->pause(false);
  ClockErr run1 = measure_clock(*a, first, rate, 1200, 20);
  // Pause: the clock stands still.
  a->pause(true);
  int64_t pa, ma, pb, mb;
  bool ca = a->clock(&pa, &ma);
  sleep_ms(300);
  bool cb = a->clock(&pb, &mb);
  CHECK(ca && cb);
  CHECK_EQ(pa, pb);
  a->pause(false);
  sleep_ms(100);
  // The pause dropped the device's buffer: its frame 0 is now the sample the clock stood at.
  ClockErr run2 = measure_clock(*a, pa, rate, 600, 20);
  stop = true;
  feeder.join();
  stop = false;
  // Seek: flush, the clock is invalid until the first new sample plays.
  a->pause(true);
  a->flush();
  CHECK(!a->clock(&pa, &ma));
  size_t from = clip.index_at(2000000);
  int64_t first2 = clip.packets[from].pts_us;
  std::thread feeder2([&] { feed(*a, clip, from, clip.packets.size(), &stop); });
  sleep_ms(300);
  CHECK(!a->clock(&pa, &ma));
  a->pause(false);
  ClockErr run3 = measure_clock(*a, first2, rate, 800, 20);
  int64_t p3, m3;
  CHECK(a->clock(&p3, &m3));
  CHECK(p3 >= first2);
  stop = true;
  feeder2.join();
  uint64_t underruns = a->info().underruns;
  a->close();
  fprintf(stderr, "  %s %s delay %d ms: play max %.2f ms (mean %.2f, n %d), after pause max %.2f, after seek max %.2f\n",
          clipname, passthrough ? "passthrough" : "pcm", delay_ms, run1.max_abs_ms, run1.mean_ms, run1.n,
          run2.max_abs_ms, run3.max_abs_ms);
  for (const ClockErr &e : {run1, run2, run3}) {
    CHECK(e.n >= 10);
    CHECK(e.max_abs_ms < 6.0);  // 4 ms output tick plus scheduling
  }
  CHECK_EQ(underruns, static_cast<uint64_t>(0));
  evidence(JsonObject()
               .add("test", "audio_clock").add("clip", clipname).add("passthrough", passthrough)
               .add("sink_delay_ms", delay_ms).add("rate", rate)
               .add("play_max_err_ms", run1.max_abs_ms).add("play_mean_err_ms", run1.mean_ms).add("play_samples", run1.n)
               .add("after_resume_max_err_ms", run2.max_abs_ms).add("after_seek_max_err_ms", run3.max_abs_ms)
               .add("paused_clock_still", pa == pb).add("underruns", static_cast<int64_t>(underruns)));
}

TEST(clock_pcm_with_sink_delay) { run_clock("flac_51side.mkv", false, 80); }
TEST(clock_truehd_passthrough_with_sink_delay) { run_clock("truehd_51.mkv", true, 80); }
TEST(clock_eac3_passthrough_no_delay) { run_clock("eac3_51.mkv", true, 0); }

TEST(clock_follows_timestamp_hole)
{
  if (!have("gap_ac3.mkv"))
    return;
  Clip clip;
  clip.open(media_dir() + "/gap_ac3.mkv");
  setenv("MAML_FAKE_ALSA_PPM", "0", 1);
  setenv("MAML_FAKE_ALSA_DELAY_MS", "0", 1);
  ModuleContext ctx;
  Hooks hooks;
  ctx.hooks = &hooks;
  auto a = create_audio_out();
  CHECK_EQ(a->open(params_for(clip, PassthroughCaps()), ctx), kOk);
  std::atomic<bool> stop{false};
  std::thread feeder([&] { feed(*a, clip, 0, clip.packets.size(), &stop); });
  sleep_ms(200);
  a->pause(false);
  // Sample through the hole at 2 s: the clock jumps by about 500 ms once.
  int64_t prev_p = kNoPts, prev_m = 0, max_jump = 0;
  for (int i = 0; i < 160; i++) {
    sleep_ms(20);
    int64_t p, m;
    if (!a->clock(&p, &m))
      continue;
    if (prev_p != kNoPts)
      max_jump = std::max(max_jump, (p - prev_p) - (m - prev_m));
    prev_p = p;
    prev_m = m;
  }
  stop = true;
  feeder.join();
  a->close();
  fprintf(stderr, "  largest clock jump %lld ms\n", static_cast<long long>(max_jump / 1000));
  CHECK(max_jump > 450000 && max_jump < 550000);
  evidence(JsonObject().add("test", "clock_timestamp_hole").add("clip", "gap_ac3.mkv")
               .add("hole_ms", 500).add("clock_jump_ms", static_cast<double>(max_jump) / 1000));
}

TEST(pause_resume_loses_nothing)
{
  if (!have("flac_51side.mkv"))
    return;
  Clip clip;
  clip.open(media_dir() + "/flac_51side.mkv");
  setenv("MAML_FAKE_ALSA_PPM", "0", 1);
  setenv("MAML_FAKE_ALSA_DELAY_MS", "0", 1);
  ModuleContext ctx;
  Hooks hooks;
  ctx.hooks = &hooks;
  auto a = create_audio_out();
  CHECK_EQ(a->open(params_for(clip, no_passthrough()), ctx), kOk);
  std::atomic<bool> stop{false};
  std::thread feeder([&] { feed(*a, clip, 0, clip.packets.size(), &stop); });
  sleep_ms(200);
  a->pause(false);
  sleep_ms(500);
  int64_t p1, m1, p2, m2, p3, m3;
  a->pause(true);
  CHECK(a->clock(&p1, &m1));
  sleep_ms(300);
  CHECK(a->clock(&p2, &m2));
  CHECK_EQ(p1, p2);
  a->pause(false);
  sleep_ms(200);
  CHECK(a->clock(&p3, &m3));
  // Resumed from where it stopped: about 200 ms later, no skip.
  int64_t moved = p3 - p1;
  fprintf(stderr, "  paused at %lld us, 200 ms after resume %lld us (moved %lld ms)\n", static_cast<long long>(p1),
          static_cast<long long>(p3), static_cast<long long>(moved / 1000));
  CHECK(moved > 120000 && moved < 260000);
  stop = true;
  feeder.join();
  a->close();
  evidence(JsonObject().add("test", "pause_resume").add("moved_ms_200ms_after_resume",
                                                                    static_cast<double>(moved) / 1000));
}

// ---------------------------------------------------------------- real ALSA code path

TEST(real_alsa_path_on_file_plugin)
{
  if (!have("eac3_51.mkv"))
    return;
  // alsa-lib's own file plugin over null: the real AlsaSink code (open with
  // NO_AUTO_*, hw/sw params, non-blocking writes, start) writes the stream
  // to a file. The mixer (hw:0) is absent and skipped with a warning.
  std::string dir = out_dir() + "/alsa-file";
  mkdirs(dir);
  std::string conf = dir + "/asound.conf", raw = dir + "/out.raw";
  unlink(raw.c_str());
  FILE *f = fopen(conf.c_str(), "w");
  fprintf(f,
          "pcm.maml_null { type null }\n"
          "pcm.maml_file { type file slave.pcm \"maml_null\" file \"%s\" format \"raw\" }\n",
          raw.c_str());
  fclose(f);
  setenv("ALSA_CONFIG_PATH", conf.c_str(), 1);
  setenv("MAML_FAKE_ALSA", "real", 1);
  Clip clip;
  clip.open(media_dir() + "/eac3_51.mkv");
  ModuleContext ctx;
  Hooks hooks;
  ctx.hooks = &hooks;
  auto a = create_audio_out();
  AudioParams p = params_for(clip, PassthroughCaps());
  p.device_override = "maml_file";
  int r = a->open(p, ctx);
  CHECK_EQ(r, kOk);
  if (r == kOk) {
    AudioOutInfo info = a->info();
    CHECK_EQ(info.rate, 192000);
    CHECK_EQ(info.channels, 2);
    a->pause(false);
    feed(*a, clip, 0, clip.packets.size());
    a->write_eos();
    for (int i = 0; i < 1000 && !a->drained(); i++)
      sleep_ms(5);
    a->close();
    std::vector<uint8_t> got = read_file(raw);
    std::vector<uint8_t> ref = spdif_reference(clip, 0);
    // The null plugin plays instantly; the file plugin writes what passed.
    bool exact = got.size() >= ref.size() && std::equal(ref.begin(), ref.end(), got.begin());
    fprintf(stderr, "  file plugin: %zu bytes, reference %zu, prefix exact %d\n", got.size(), ref.size(), exact);
    CHECK(exact);
    evidence(JsonObject().add("test", "real_alsa_file_plugin").add("clip", "eac3_51.mkv")
                 .add("bytes", static_cast<int64_t>(got.size())).add("reference_bytes", static_cast<int64_t>(ref.size()))
                 .add("bit_exact_prefix", exact));
  }
  unsetenv("MAML_FAKE_ALSA");
  unsetenv("ALSA_CONFIG_PATH");
}

int main(int argc, char **argv)
{
  std::string out = out_dir();
  mkdirs(out);
  setenv("MAML_FAKE_HW", "1", 1);
  setenv("MAML_SYSFS_ROOT", (out + "/sysfs").c_str(), 1);
  setenv("MAML_FAKE_HW_LOG", (out + "/fake-hw.jsonl").c_str(), 1);
  if (const char *ev = getenv("MAML_EVIDENCE_DIR")) {
    mkdirs(ev);
    g_evidence = fopen((std::string(ev) + "/test_audio.jsonl").c_str(), "w");
  }
  av_log_set_level(AV_LOG_ERROR);
  int r = check::run_all(argc, argv);
  if (g_evidence)
    fclose(g_evidence);
  return r;
}
