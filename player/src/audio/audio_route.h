// SPDX-License-Identifier: GPL-2.0-or-later
//
// Where an audio stream goes on the AM9 Pro (S6, card AMLAUGESOUND): the
// ALSA device, the IEC 61937 wire format, the HDMITX mixer routing, and for
// decoded PCM the channel order of the sink.
//
// The device choice, mixer routing, AES bits and wire rates follow CoreELEC
// Kodi, branch aml-5.15.196-22.0, commit
// 7f0e2c6a2566d85625fd295bf7135baa0db3dd01 (described, with line numbers, in
// CoreELEC's Kodi, branch aml-5.15.196-22.0):
//   xbmc/cores/AudioEngine/Sinks/AESinkALSA.cpp (aml_configure_simple_control,
//     Initialize, GetAESParams, GetChannelLayoutLegacy, GetAlternateLayoutForm)
//   xbmc/cores/AudioEngine/Engines/ActiveAE/ActiveAESink.cpp (SupportsFormat)
//   xbmc/cores/AudioEngine/Utils/AEBitstreamPacker.cpp (output rates)
//   Copyright (C) 2005-2018 Team Kodi, https://kodi.tv
//   SPDX-License-Identifier: GPL-2.0-or-later
// No Kodi code is copied; the logic is re-implemented from that description
// and from an earlier test program (proven on the box).
#pragma once

#include <string>
#include <vector>

extern "C" {
#include <libavcodec/codec_par.h>
#include <libavutil/channel_layout.h>
}

#include "media_types.h"

namespace maml {
namespace audio {

// Kodi's IEC958_mode_codec (AESinkALSA.h:22-25). The value is the item index
// of the mixer enums "Audio spdif_b format", "Audio I2S to HDMITX Format" and
// "Audio spdif format" on this kernel.
enum class AmlCodec : int {
  StereoPcm = 0,
  DtsRaw = 1,
  DolbyDigital = 2,
  Dts = 3,
  DdPlus = 4,
  DtsHd = 5,
  MultiChannelLpcm = 6,
  TrueHd = 7,
  DtsHdMa = 8,
};
// The driver's item name for the enum value ("Dolby TrueHD", ...).
const char *aml_codec_item(AmlCodec c);

extern const char *const kDevSurround71;  // surround71:CARD=AMLAUGESOUND,DEV=0 (softvol, plug, hw 3 TDM-B)
extern const char *const kDevHdmi;        // hdmi:CARD=AMLAUGESOUND,DEV=0 (hw 0 SPDIF-B, S16_LE)
extern const char *const kMixerCard;      // hw:0 (Kodi takes the number from DEV=, which is 0 too)

// Mixer control names.
extern const char *const kCtlSourceSelect;  // HDMITX Audio Source Select
extern const char *const kCtlSpdifBFormat;  // Audio spdif_b format
extern const char *const kCtlI2sFormat;     // Audio I2S to HDMITX Format
extern const char *const kCtlSpdifFormat;   // Audio spdif format
extern const char *const kCtlLpcmVolume;    // LPCM Playback Volume (softvol of surround71)

struct Route {
  bool passthrough = false;
  // What goes to the sink: "truehd", "dtshd-ma", "dtshd-hra", "dts", "eac3",
  // "ac3" (IEC 61937) or "pcm".
  std::string format;
  AmlCodec codec = AmlCodec::StereoPcm;
  std::string source;  // HDMITX Audio Source Select item: "Tdm_B" or "Spdif_b"
  std::string device;  // ALSA name without AES arguments
  bool aes = false;    // Kodi appends AES0..3 for hdmi: (not for surround71)
  int channels = 2;    // sink channels (fixed for passthrough)
  int rate = 48000;    // sink rate (fixed for passthrough)
  int dtshd_rate = 0;  // spdif muxer "dtshd_rate"; 0 = not set
  // The device passes softvol "LPCM Playback Volume": a bitstream on it is
  // bit-exact only at 255,255.
  bool via_softvol = false;
};

// What the display or receiver says it takes: aud_cap of the HDMI driver, the
// audio formats of its EDID.
struct SinkCaps {
  bool known = false;  // false: no list (nothing connected): nothing is ruled out
  PassthroughCaps formats;
  int pcm_channels = 8;
};
SinkCaps parse_aud_cap(const std::string &text);
// aud_cap now. MAML_IGNORE_AUD_CAP=1 answers "not known", for a receiver whose
// EDID leaves out formats it does take.
SinkCaps read_sink_caps();
// The formats that are both wanted and taken.
PassthroughCaps allowed_formats(const PassthroughCaps &want, const SinkCaps &sink);
// The channel maps with no more channels than the sink takes as PCM; never
// empty as long as maps has a stereo one.
std::vector<std::vector<int>> maps_for_sink(std::vector<std::vector<int>> maps, const SinkCaps &sink);

// Chooses passthrough when caps allow the stream's format, else PCM decode
// (route.passthrough false; channels and rate then come from pcm_route once
// the channel plan is known).
//   TrueHD           surround71, 8 ch x 192 kHz (176.4 kHz for 44.1k sources), Tdm_B, enum 7
//   DTS-HD MA        surround71, 8 ch x 192 kHz, dtshd_rate 768000, Tdm_B, enum 8
//   DTS-HD HRA       hdmi:, 2 ch x 192 kHz, dtshd_rate 192000, Spdif_b, enum 5
//   DTS (core)       hdmi:, 2 ch x source rate, Spdif_b, enum 3 (also DTS-HD when
//                    only "dts" passthrough is on: the muxer strips to the core)
//   E-AC-3           hdmi:, 2 ch x 4x source rate, Spdif_b, enum 4
//   AC-3             hdmi:, 2 ch x source rate, Spdif_b, enum 2
Route choose_route(const AVCodecParameters *cp, const PassthroughCaps &caps);

// The route of decoded PCM with this many sink channels (surround71; enum 6
// and Tdm_B above 2 channels, else enum 0 and Spdif_b, as Kodi).
Route pcm_route(int channels, int rate);

// ",AES0=0x06,AES1=0x82,AES2=0x00,AES3=0x.." for the hdmi: device
// (AESinkALSA.cpp:555-581). On this box the hook control does not exist, so
// alsa-lib drops them; they are sent as Kodi sends them.
std::string aes_suffix(const Route &r);

// ---- channel mapping for decoded PCM

// SND_CHMAP_* positions of the box's TDM-B device (hw 3), the four fixed
// maps it lists ("Playback Channel Map", device 3):
// FL FR / FL FR LFE FC / FL FR LFE FC RL RR / FL FR LFE FC RL RR RLC RRC.
std::vector<std::vector<int>> box_tdm_b_chmaps();

// How decoded audio is laid into the sink's channels.
struct ChannelPlan {
  int sink_channels = 0;
  std::vector<int> sink_map;  // SND_CHMAP_* per sink slot
  // Layout libswresample produces (native order). Equal to the source when
  // every source channel has a slot; else a downmix target.
  AVChannelLayout mix_layout = AV_CHANNEL_LAYOUT_STEREO;
  std::vector<int> slot_of;  // sink slot for each channel of mix_layout, in order
  bool rematrix = false;     // mix_layout differs from the source
  std::string describe() const;  // "FL>0 FR>1 FC>3 LFE>2 SL>4 SR>5 of FL,FR,LFE,FC,RL,RR"
};

// Picks the smallest sink map that holds every source channel, with Kodi's
// reading of HDMI maps: RL/RR are the back pair when the source has no side
// pair, and side + back 7.1 lands as SL/SR in RL/RR and BL/BR in RLC/RRC
// (CEA-861, GetAlternateLayoutForm). Mono goes to FL+FR. A source with
// channels no map holds is downmixed to the largest map.
ChannelPlan plan_channels(const AVChannelLayout &src, const std::vector<std::vector<int>> &sink_maps);

// Same, for one fixed sink map (the opened device).
ChannelPlan plan_for_sink(const AVChannelLayout &src, const std::vector<int> &sink_map);

std::string chmap_name(int pos);  // "FL", "RLC", ...

}  // namespace audio
}  // namespace maml
