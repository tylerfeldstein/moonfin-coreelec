// SPDX-License-Identifier: GPL-2.0-or-later
//
// Subtitle decoding: text cues (SRT, ASS/SSA, WebVTT, mov_text) and bitmap
// subtitles (PGS, DVB, DVD) decoded with libavcodec into RGBA rectangles.
// Implemented in src/subs. The core turns the output into
// subtitle_text and subtitle_bitmap events (times shifted to title time,
// bitmaps copied into maml_rgba_buffer allocations the receiver frees).
//
// Calls: open/close/flush from the control thread, decode from the
// subtitle feeder thread, never two at the same time.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "common.h"
#include "hooks.h"
#include "media_types.h"

namespace maml {

struct SubtitleCue {
  enum class Kind {
    Text,    // plain text, lines separated by "\n"; simple markup (<i>, <b>) kept
    Ass,     // one ASS Dialogue line as libavcodec gives it ("ReadOrder,Layer,Style,...")
    Bitmap,  // one or more rects (PGS composition, DVB page)
    Clear,   // clear what is shown at start_us (PGS empty composition)
  };
  Kind kind = Kind::Text;
  int64_t start_us = kNoPts;  // media time
  int64_t end_us = kNoPts;    // kNoPts: until the next cue

  std::string text;  // Text and Ass

  // Bitmap: each rect is straight-alpha RGBA, rows of stride bytes, placed
  // at x, y on a canvas of canvas_width x canvas_height (the stream's video
  // size, or SubtitleParams::video_width/height when the stream gives none).
  struct Rect {
    int x = 0, y = 0, width = 0, height = 0, stride = 0;
    std::vector<uint8_t> rgba;
    // The object is marked forced (PGS composition object forced_on_flag,
    // DVD forced start command, AV_SUBTITLE_FLAG_FORCED). Added
    // so a "forced only" renderer can filter; text cues have no such flag
    // (theirs is the track disposition in the "tracks" event).
    bool forced = false;
  };
  std::vector<Rect> rects;
  int canvas_width = 0, canvas_height = 0;
};

class SubtitleDec {
 public:
  virtual ~SubtitleDec() = default;

  // Opens a decoder for the stream. Returns kOk or MAML_ERR_UNSUPPORTED
  // (the core reports a recoverable error and shows no subtitles).
  virtual int open(const SubtitleParams &params, const ModuleContext &ctx) = 0;

  // Decodes one packet and appends zero or more cues to out. Returns kOk
  // or a MAML_ERR_* for a broken packet (reported at debug level, skipped).
  virtual int decode(const Packet &packet, std::vector<SubtitleCue> &out) = 0;

  // Forgets partial state (PGS segments, pending end times). Called on seek.
  virtual void flush() = 0;

  virtual void close() = 0;
};

// Defined by the implementation in src/subs.
std::unique_ptr<SubtitleDec> create_subtitle_dec();

}  // namespace maml
