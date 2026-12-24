// SPDX-License-Identifier: GPL-2.0-or-later
//
// Route and channel plan; see audio_route.h for the Kodi reference and
// its notice.
#include "audio_route.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "hw.h"

extern "C" {
#include <libavcodec/defs.h>
}

namespace maml {
namespace audio {

const char *const kDevSurround71 = "surround71:CARD=AMLAUGESOUND,DEV=0";
const char *const kDevHdmi = "hdmi:CARD=AMLAUGESOUND,DEV=0";
const char *const kMixerCard = "hw:0";
const char *const kCtlSourceSelect = "HDMITX Audio Source Select";
const char *const kCtlSpdifBFormat = "Audio spdif_b format";
const char *const kCtlI2sFormat = "Audio I2S to HDMITX Format";
const char *const kCtlSpdifFormat = "Audio spdif format";
const char *const kCtlLpcmVolume = "LPCM Playback Volume";

const char *aml_codec_item(AmlCodec c)
{
  switch (c) {
  case AmlCodec::StereoPcm: return "Stereo PCM";
  case AmlCodec::DtsRaw: return "DTS RAW Mode";
  case AmlCodec::DolbyDigital: return "Dolby Digital";
  case AmlCodec::Dts: return "DTS";
  case AmlCodec::DdPlus: return "Dolby Digital Plus";
  case AmlCodec::DtsHd: return "DTS-HD";
  case AmlCodec::MultiChannelLpcm: return "Multi-channel LPCM";
  case AmlCodec::TrueHd: return "Dolby TrueHD";
  case AmlCodec::DtsHdMa: return "DTS-HD MA";
  }
  return "?";
}

static Route tdm_b(const char *format, AmlCodec codec, int rate, int dtshd_rate)
{
  Route r;
  r.passthrough = true;
  r.format = format;
  r.codec = codec;
  r.source = "Tdm_B";
  r.device = kDevSurround71;
  r.aes = false;
  r.channels = 8;
  r.rate = rate;
  r.dtshd_rate = dtshd_rate;
  r.via_softvol = true;
  return r;
}

static Route spdif_b(const char *format, AmlCodec codec, int rate, int dtshd_rate)
{
  Route r;
  r.passthrough = true;
  r.format = format;
  r.codec = codec;
  r.source = "Spdif_b";
  r.device = kDevHdmi;
  r.aes = true;
  r.channels = 2;
  r.rate = rate;
  r.dtshd_rate = dtshd_rate;
  return r;
}

// One line per format, for example:
//   PCM, 2 ch, 32/44.1/48 kHz, 16/20/24 bit
//   Dolby_Digital+/ATMOS, 8 ch, 44.1/48 kHz, DepValue 0x3
// TrueHD is listed as "MAT", which is how HDMI carries it.
SinkCaps parse_aud_cap(const std::string &text)
{
  SinkCaps s;
  s.formats = {false, false, false, false, false};
  s.pcm_channels = 2;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    size_t comma = line.find(',');
    int ch = 0;
    if (comma == std::string::npos || sscanf(line.c_str() + comma, ", %d ch", &ch) != 1)
      continue;
    std::string name = line.substr(0, comma);
    s.known = true;
    if (name == "PCM")
      s.pcm_channels = std::max(s.pcm_channels, ch);
    else if (name == "AC-3")
      s.formats.ac3 = true;
    else if (name.rfind("Dolby_Digital+", 0) == 0)
      s.formats.eac3 = true;
    else if (name == "MAT")
      s.formats.truehd = true;
    else if (name == "DTS")
      s.formats.dts = true;
    else if (name == "DTS-HD")
      s.formats.dtshd = true;
  }
  return s.known ? s : SinkCaps();
}

SinkCaps read_sink_caps()
{
  const char *ignore = getenv("MAML_IGNORE_AUD_CAP");
  std::string text;
  if ((ignore && strcmp(ignore, "1") == 0) || !hw::read_text("/sys/class/amhdmitx/amhdmitx0/aud_cap", &text))
    return SinkCaps();
  return parse_aud_cap(text);
}

PassthroughCaps allowed_formats(const PassthroughCaps &want, const SinkCaps &sink)
{
  if (!sink.known)
    return want;
  PassthroughCaps c;
  c.ac3 = want.ac3 && sink.formats.ac3;
  c.eac3 = want.eac3 && sink.formats.eac3;
  c.truehd = want.truehd && sink.formats.truehd;
  c.dts = want.dts && sink.formats.dts;
  c.dtshd = want.dtshd && sink.formats.dtshd;
  return c;
}

std::vector<std::vector<int>> maps_for_sink(std::vector<std::vector<int>> maps, const SinkCaps &sink)
{
  if (sink.known)
    maps.erase(std::remove_if(maps.begin(), maps.end(),
                              [&](const std::vector<int> &m) { return static_cast<int>(m.size()) > sink.pcm_channels; }),
               maps.end());
  return maps;
}

Route choose_route(const AVCodecParameters *cp, const PassthroughCaps &caps)
{
  int sr = cp->sample_rate > 0 ? cp->sample_rate : 48000;
  switch (cp->codec_id) {
  case AV_CODEC_ID_TRUEHD:
    if (caps.truehd)
      return tdm_b("truehd", AmlCodec::TrueHd, sr % 44100 == 0 ? 176400 : 192000, 0);
    break;
  case AV_CODEC_ID_DTS: {
    bool ma = cp->profile == AV_PROFILE_DTS_HD_MA || cp->profile == AV_PROFILE_DTS_HD_MA_X ||
              cp->profile == AV_PROFILE_DTS_HD_MA_X_IMAX;
    bool hra = cp->profile == AV_PROFILE_DTS_HD_HRA;
    if (ma && caps.dtshd)
      return tdm_b("dtshd-ma", AmlCodec::DtsHdMa, 192000, 768000);
    if (hra && caps.dtshd)
      return spdif_b("dtshd-hra", AmlCodec::DtsHd, 192000, 192000);
    // DTS core, or DTS-HD with only core passthrough allowed: without
    // dtshd_rate the spdif muxer sends the core and drops the extension
    // (Kodi's pt-dts).
    if (caps.dts)
      return spdif_b("dts", AmlCodec::Dts, sr, 0);
    break;
  }
  case AV_CODEC_ID_EAC3:
    if (caps.eac3)
      return spdif_b("eac3", AmlCodec::DdPlus, sr * 4, 0);
    break;
  case AV_CODEC_ID_AC3:
    if (caps.ac3)
      return spdif_b("ac3", AmlCodec::DolbyDigital, sr, 0);
    break;
  default:
    break;
  }
  int ch = cp->ch_layout.nb_channels > 0 ? cp->ch_layout.nb_channels : 2;
  Route r = pcm_route(ch > 2 ? 8 : 2, sr);
  return r;
}

Route pcm_route(int channels, int rate)
{
  Route r;
  r.passthrough = false;
  r.format = "pcm";
  r.codec = channels > 2 ? AmlCodec::MultiChannelLpcm : AmlCodec::StereoPcm;
  // AESinkALSA.cpp aml_configure_simple_control: multichannel LPCM on
  // surround71 is Tdm_B on S5 and later; everything else Spdif_b.
  r.source = channels > 2 ? "Tdm_B" : "Spdif_b";
  r.device = kDevSurround71;
  r.aes = false;
  r.channels = channels;
  r.rate = rate;
  r.via_softvol = true;
  return r;
}

std::string aes_suffix(const Route &r)
{
  unsigned aes3;
  if (r.channels == 8)
    aes3 = 0x09;
  else
    switch (r.rate) {
    case 192000: aes3 = 0x0e; break;
    case 176400: aes3 = 0x0c; break;
    case 96000: aes3 = 0x0a; break;
    case 88200: aes3 = 0x08; break;
    case 48000: aes3 = 0x02; break;
    case 44100: aes3 = 0x00; break;
    case 32000: aes3 = 0x03; break;
    default: aes3 = 0x01; break;
    }
  char buf[64];
  snprintf(buf, sizeof(buf), ",AES0=0x%02x,AES1=0x82,AES2=0x00,AES3=0x%02x", r.passthrough ? 0x06 : 0x04, aes3);
  return buf;
}

// ---------------------------------------------------------------- channels

std::vector<std::vector<int>> box_tdm_b_chmaps()
{
  return {
      {SND_CHMAP_FL, SND_CHMAP_FR},
      {SND_CHMAP_FL, SND_CHMAP_FR, SND_CHMAP_LFE, SND_CHMAP_FC},
      {SND_CHMAP_FL, SND_CHMAP_FR, SND_CHMAP_LFE, SND_CHMAP_FC, SND_CHMAP_RL, SND_CHMAP_RR},
      {SND_CHMAP_FL, SND_CHMAP_FR, SND_CHMAP_LFE, SND_CHMAP_FC, SND_CHMAP_RL, SND_CHMAP_RR, SND_CHMAP_RLC,
       SND_CHMAP_RRC},
  };
}

std::string chmap_name(int pos)
{
  const char *n = snd_pcm_chmap_name(static_cast<snd_pcm_chmap_position>(pos));
  return n ? n : "?";
}

namespace {

constexpr int kNone = -1;

// The FFmpeg channel a sink position carries. Two readings: direct (RL/RR =
// back pair) and alternate (Kodi's GetAlternateLayoutForm for HDMI maps:
// with RLC/RRC present, RL/RR = side pair and RLC/RRC = back pair; without
// them, RL/RR = side pair).
int av_for_pos(int pos, bool alternate, bool has_rlc)
{
  switch (pos) {
  case SND_CHMAP_FL: return AV_CHAN_FRONT_LEFT;
  case SND_CHMAP_FR: return AV_CHAN_FRONT_RIGHT;
  case SND_CHMAP_FC: return AV_CHAN_FRONT_CENTER;
  case SND_CHMAP_LFE: return AV_CHAN_LOW_FREQUENCY;
  case SND_CHMAP_SL: return AV_CHAN_SIDE_LEFT;
  case SND_CHMAP_SR: return AV_CHAN_SIDE_RIGHT;
  case SND_CHMAP_RC: return AV_CHAN_BACK_CENTER;
  case SND_CHMAP_FLC: return AV_CHAN_FRONT_LEFT_OF_CENTER;
  case SND_CHMAP_FRC: return AV_CHAN_FRONT_RIGHT_OF_CENTER;
  case SND_CHMAP_TFL: return AV_CHAN_TOP_FRONT_LEFT;
  case SND_CHMAP_TFR: return AV_CHAN_TOP_FRONT_RIGHT;
  case SND_CHMAP_TFC: return AV_CHAN_TOP_FRONT_CENTER;
  case SND_CHMAP_TC: return AV_CHAN_TOP_CENTER;
  case SND_CHMAP_TRL: return AV_CHAN_TOP_BACK_LEFT;
  case SND_CHMAP_TRR: return AV_CHAN_TOP_BACK_RIGHT;
  case SND_CHMAP_TRC: return AV_CHAN_TOP_BACK_CENTER;
  case SND_CHMAP_RL:
    return alternate ? AV_CHAN_SIDE_LEFT : AV_CHAN_BACK_LEFT;
  case SND_CHMAP_RR:
    return alternate ? AV_CHAN_SIDE_RIGHT : AV_CHAN_BACK_RIGHT;
  case SND_CHMAP_RLC:
    return alternate && has_rlc ? AV_CHAN_BACK_LEFT : kNone;
  case SND_CHMAP_RRC:
    return alternate && has_rlc ? AV_CHAN_BACK_RIGHT : kNone;
  default:
    return kNone;
  }
}

bool map_has(const std::vector<int> &m, int pos)
{
  for (int p : m)
    if (p == pos)
      return true;
  return false;
}

// Mask of FFmpeg channels the sink map carries under one reading, and the
// slot of each channel.
uint64_t reading_mask(const std::vector<int> &map, bool alternate, std::vector<int> *slot_by_chan)
{
  bool has_rlc = map_has(map, SND_CHMAP_RLC) || map_has(map, SND_CHMAP_RRC);
  uint64_t mask = 0;
  if (slot_by_chan)
    slot_by_chan->assign(64, kNone);
  for (size_t i = 0; i < map.size(); i++) {
    int ch = av_for_pos(map[i], alternate, has_rlc);
    if (ch == kNone || ch >= 64)
      continue;
    if (mask & (1ULL << ch))
      continue;
    mask |= 1ULL << ch;
    if (slot_by_chan)
      (*slot_by_chan)[ch] = static_cast<int>(i);
  }
  return mask;
}

uint64_t layout_mask(const AVChannelLayout &l)
{
  if (l.order == AV_CHANNEL_ORDER_NATIVE)
    return l.u.mask;
  AVChannelLayout d;
  av_channel_layout_default(&d, l.nb_channels > 0 ? l.nb_channels : 2);
  uint64_t m = d.order == AV_CHANNEL_ORDER_NATIVE ? d.u.mask : AV_CH_LAYOUT_STEREO;
  av_channel_layout_uninit(&d);
  return m;
}

ChannelPlan make_plan(uint64_t mix_mask, const std::vector<int> &map, const std::vector<int> &slot_by_chan,
                      bool rematrix)
{
  ChannelPlan p;
  p.sink_channels = static_cast<int>(map.size());
  p.sink_map = map;
  av_channel_layout_uninit(&p.mix_layout);
  av_channel_layout_from_mask(&p.mix_layout, mix_mask);
  p.rematrix = rematrix;
  for (int i = 0; i < p.mix_layout.nb_channels; i++) {
    int ch = av_channel_layout_channel_from_index(&p.mix_layout, i);
    p.slot_of.push_back(ch >= 0 && ch < 64 ? slot_by_chan[ch] : kNone);
  }
  return p;
}

}  // namespace

std::string ChannelPlan::describe() const
{
  std::string s;
  for (size_t i = 0; i < slot_of.size(); i++) {
    char name[32];
    av_channel_name(name, sizeof(name), av_channel_layout_channel_from_index(&mix_layout, static_cast<unsigned>(i)));
    s += std::string(i ? " " : "") + name + ">" + std::to_string(slot_of[i]);
  }
  s += " of ";
  for (size_t i = 0; i < sink_map.size(); i++)
    s += (i ? "," : "") + chmap_name(sink_map[i]);
  if (rematrix)
    s += " (downmix)";
  return s;
}

ChannelPlan plan_for_sink(const AVChannelLayout &src, const std::vector<int> &sink_map)
{
  uint64_t src_mask = layout_mask(src);
  std::vector<int> slots;
  if (src_mask == AV_CH_LAYOUT_MONO) {
    // Mono to both front speakers (libswresample spreads FC over FL+FR).
    uint64_t m = reading_mask(sink_map, false, &slots);
    if ((m & AV_CH_LAYOUT_STEREO) == AV_CH_LAYOUT_STEREO)
      return make_plan(AV_CH_LAYOUT_STEREO, sink_map, slots, true);
  }
  for (bool alt : {false, true}) {
    uint64_t m = reading_mask(sink_map, alt, &slots);
    if ((m & src_mask) == src_mask)
      return make_plan(src_mask, sink_map, slots, false);
  }
  // Downmix to what the map carries, side pair preferred (alternate reading).
  uint64_t m_alt = reading_mask(sink_map, true, &slots);
  return make_plan(m_alt, sink_map, slots, true);
}

ChannelPlan plan_channels(const AVChannelLayout &src, const std::vector<std::vector<int>> &sink_maps)
{
  uint64_t src_mask = layout_mask(src);
  const std::vector<int> *largest = nullptr;
  for (const auto &map : sink_maps) {
    if (!largest || map.size() > largest->size())
      largest = &map;
  }
  if (!largest) {
    std::vector<int> stereo = {SND_CHMAP_FL, SND_CHMAP_FR};
    return plan_for_sink(src, stereo);
  }
  if (src_mask == AV_CH_LAYOUT_MONO || src_mask == AV_CH_LAYOUT_STEREO) {
    for (const auto &map : sink_maps)
      if (map.size() == 2)
        return plan_for_sink(src, map);
  }
  // Smallest map holding every source channel under either reading.
  const std::vector<int> *best = nullptr;
  for (const auto &map : sink_maps) {
    bool fits = false;
    for (bool alt : {false, true}) {
      uint64_t m = reading_mask(map, alt, nullptr);
      fits |= (m & src_mask) == src_mask;
    }
    if (fits && (!best || map.size() < best->size()))
      best = &map;
  }
  return plan_for_sink(src, best ? *best : *largest);
}

}  // namespace audio
}  // namespace maml
