// SPDX-License-Identifier: GPL-2.0-or-later
//
// External subtitle files given by URL (Jellyfin's sidecar streams:
// /Videos/{id}/{source}/Subtitles/{index}/0/Stream.{srt,vtt,ass,sup}),
// Used by the player core.
//
// The whole file is read once with libavformat (subtitle files are small:
// a two-hour PGS .sup is about 30 MB of compressed segments) and kept as
// packets. Cues are decoded with the same SubtitleDec as embedded tracks,
// lazily, as playback reaches them, so a bitmap track never holds more
// than the cues around the position in RGBA.
//
// Wiring into the core (options_json "external_subtitles", track list,
// selection, the feeder) is in src/core (options.cpp, player.cpp); it was
// Called by the player core.
#pragma once

#include <atomic>
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

#include "json.h"
#include "media_types.h"
#include "subtitle_dec.h"

struct AVPacket;
struct AVCodecParameters;

namespace maml {

// One entry of options_json "external_subtitles".
struct ExternalSubtitleSpec {
  std::string url;       // http(s), file: or a local path
  std::string language;  // ISO 639-2, as the "tracks" event lists it
  std::string title;
  // libavformat demuxer name ("srt", "ass", "webvtt", "sup", ...); empty:
  // probed from the content and the URL's extension.
  std::string format;
  bool forced = false, is_default = false, hearing_impaired = false;
};

// Parses the "external_subtitles" value: an array of objects with "url"
// (required), "language", "title", "format", "forced", "default",
// "hearing_impaired". Absent or null gives an empty list.
bool parse_external_subtitles(const JsonValue *value, std::vector<ExternalSubtitleSpec> &out, std::string *error);

class ExternalSubtitleTrack {
 public:
  ExternalSubtitleTrack() = default;
  ~ExternalSubtitleTrack();
  ExternalSubtitleTrack(const ExternalSubtitleTrack &) = delete;
  ExternalSubtitleTrack &operator=(const ExternalSubtitleTrack &) = delete;

  // Reads the file. http_headers is "Name: value\r\n" lines (as
  // headers_to_http builds them for the title). media_offset_us is the
  // title's container start time: the file counts from 0, the player's
  // media time from the container start, so every cue is moved by it.
  // abort, when given, stops a slow read (checked by libavformat's
  // interrupt callback). Returns kOk, MAML_ERR_IO or MAML_ERR_UNSUPPORTED.
  int load(const ExternalSubtitleSpec &spec, const std::string &http_headers, int timeout_ms,
           int64_t media_offset_us, const std::atomic<bool> *abort = nullptr);

  // The "tracks" entry for this file. index is set by the caller (the core
  // numbers external tracks after the container's streams).
  TrackInfo info(int index) const;
  // ASS/SSA script header, sent once when the track is selected; empty
  // for other formats.
  const std::string &ass_header() const { return ass_header_; }
  bool loaded() const { return par_ != nullptr; }
  size_t packet_count() const { return packets_.size(); }

  // Opens the decoder; the first pump() then starts with what is on screen
  // at pos_us (media time). video_width/height are the canvas fallback.
  int start(int64_t pos_us, int video_width, int video_height, const ModuleContext &ctx);
  // After a seek: the next pump() starts again with what is on screen at
  // pos_us.
  void seek(int64_t pos_us);
  // Appends every cue not given yet whose packet starts at or before
  // until_us (media time). The core calls it from its subtitle feeder with
  // until_us = position + how far ahead it wants cues.
  void pump(int64_t until_us, std::vector<SubtitleCue> &out);
  void stop();

 private:
  struct Pkt {
    AVPacket *pkt = nullptr;
    int64_t pts_us = 0;  // file time, microseconds
    int64_t duration_us = 0;
  };
  void clear();
  void decode_one(size_t i, std::vector<SubtitleCue> &out);

  ExternalSubtitleSpec spec_;
  AVCodecParameters *par_ = nullptr;
  AVRational time_base_{1, 1000};
  bool bitmap_ = false;
  std::string ass_header_;
  std::vector<Pkt> packets_;  // sorted by pts
  int64_t offset_us_ = 0;

  std::unique_ptr<SubtitleDec> dec_;
  size_t next_ = 0;            // first packet not given yet
  std::vector<size_t> pending_;  // packets before next_ still on screen at the seek position
};

}  // namespace maml
