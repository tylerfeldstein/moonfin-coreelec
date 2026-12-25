// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the core knows about a title and hands to the modules: the player
// options, the video description (codec parameters plus the Dolby Vision
// record), the audio and subtitle stream descriptions.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "json.h"

extern "C" {
#include <libavcodec/codec_par.h>
#include <libavutil/rational.h>
}

namespace maml {

// options_json "dv".
enum class DvPolicy {
  Auto,  // Dolby Vision on when the title has it; FEL vs MEL from the RPU el_type
  Fel,   // treat a Profile 4/7 title with an EL as FEL
  Mel,   // treat a Profile 4/7 title with an EL as MEL
  Off,   // play the base layer only, as HDR10/SDR (debug; never a conversion)
};
const char *dv_policy_name(DvPolicy p);

// options_json "passthrough": which bitstream formats the sink takes.
struct PassthroughCaps {
  bool ac3 = true;
  bool eac3 = true;
  bool truehd = true;
  bool dts = true;    // DTS core
  bool dtshd = true;  // DTS-HD HRA and MA
};

// Everything parsed from options_json, plus values the API changes later.
struct PlayerOptions {
  int audio_index = -1;     // -1: the default track
  int subtitle_index = -1;  // -1: off
  bool autoplay = true;
  DvPolicy dv = DvPolicy::Auto;
  PassthroughCaps passthrough;
  std::string menu_mode = "2160p60hz";  // display mode put back on stop
  bool match_refresh = true;            // switch the output to the title's rate
  std::string audio_device;             // ALSA name overriding the route; empty = route
  std::string user_agent;
  int network_timeout_ms = 15000;
  int preroll_ms = 1000;
  int max_ahead_ms = 8000;
  int max_queue_mb = 96;
  // True when the caller owns the screen alone (amlplay). False (default):
  // a shell draws on the primary plane and it is never taken off the CRTC.
  bool standalone = false;
  // Read the header, report duration, tracks and video, then end (state
  // ended, reason "probed") without opening any output. For track lists.
  bool probe_only = false;
  // "external_subtitles": sidecar files by URL, kept as given and checked
  // by parse_external_subtitles (src/subs/external_subs.h). The player
  // lists them as subtitle tracks after the container's streams.
  JsonValue external_subtitles;
};

enum class HdrType { Sdr, Hdr10, Hdr10Plus, Hlg, DolbyVision };
const char *hdr_type_name(HdrType t);

// The container's Dolby Vision configuration record (dvcC/dvvC).
struct DvConfig {
  bool present = false;
  int version_major = 0, version_minor = 0;
  int profile = 0;  // 0: no Dolby Vision
  int level = 0;
  bool rpu_present = false;
  bool el_present = false;
  bool bl_present = false;
  int bl_compat_id = 0;
};

// What the "video" event reports. The core fills it from the header; the
// video module may refine it (fel from the RPU el_type, hdr10plus from SEI)
// through PlayerHooks::update_video_info.
struct VideoInfo {
  int stream_index = -1;
  std::string codec;    // avcodec_get_name, e.g. "hevc"
  std::string profile;  // avcodec_profile_name, e.g. "Main 10"
  int width = 0, height = 0;
  int bit_depth = 8;
  AVRational frame_rate{0, 1};
  bool uneven_rate = false;  // frame_rate is only an average
  DvConfig dv;
  bool fel = false;                    // decision in effect
  std::string fel_source = "config";  // "config" or "rpu"
  HdrType hdr = HdrType::Sdr;
  std::string color_trc;        // av_color_transfer_name
  std::string color_primaries;  // av_color_primaries_name
};

// Given to VideoOut::open.
struct VideoParams {
  int stream_index = -1;
  // Owned by the demuxer; valid until the core closes the video module
  // (the core closes every module before it closes the demuxer).
  const AVCodecParameters *codecpar = nullptr;
  AVRational time_base{1, 1000};
  VideoInfo info;          // the header's view, including the DV record
  DvPolicy dv_policy = DvPolicy::Auto;
  int64_t start_pts_us = 0;  // the first media time the core will play (open position or seek target)
};

// Given to AudioOut::open.
struct AudioParams {
  int stream_index = -1;
  const AVCodecParameters *codecpar = nullptr;  // same lifetime rule as VideoParams
  AVRational time_base{1, 1000};
  PassthroughCaps passthrough;
  std::string device_override;  // PlayerOptions::audio_device
};

// Given to SubtitleDec::open.
struct SubtitleParams {
  int stream_index = -1;
  const AVCodecParameters *codecpar = nullptr;  // extradata holds the ASS header for ASS/SSA
  AVRational time_base{1, 1000};
  int video_width = 0, video_height = 0;  // the canvas when the stream gives none
};

// A demuxer stream, as the "tracks" event lists it.
struct TrackInfo {
  int index = -1;
  int type = -1;  // AVMediaType
  std::string codec, profile, language, title;
  int channels = 0;
  std::string channel_layout;
  int sample_rate = 0;
  int width = 0, height = 0;
  bool bitmap = false;  // subtitle: PGS, DVB, DVD
  bool is_default = false, forced = false, hearing_impaired = false, visual_impaired = false,
       commentary = false, original = false, dub = false;
};

// A stream that took over from the selected one while a live title plays: the
// server went over to another source inside the same connection. Everything a
// module needs to open for it.
struct StreamFormat {
  StreamFormat() : codecpar(avcodec_parameters_alloc()) {}
  ~StreamFormat() { avcodec_parameters_free(&codecpar); }
  StreamFormat(const StreamFormat &) = delete;
  StreamFormat &operator=(const StreamFormat &) = delete;

  int index = -1;
  AVCodecParameters *codecpar;
  AVRational time_base{1, 90000};
  VideoInfo video;                // for a video stream
  std::vector<TrackInfo> tracks;  // every stream of the title as it is now
};

}  // namespace maml
