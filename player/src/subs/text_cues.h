// SPDX-License-Identifier: GPL-2.0-or-later
//
// Text subtitle payloads to the text of a SubtitleCue. Pure
// functions with no libavcodec state, so the unit tests can call them on
// hand-made payloads.
//
// The cue text follows subtitle_dec.h: lines separated by "\n", simple
// markup kept as <i>, <b>, <u> (Moonfin's cue renderer strips tags it does
// not draw, lib/playback/subtitle_cues.dart). An SRT-style "{\anN}" at the
// very start is kept as the position hint Moonfin already understands
// (lib/playback/web_subtitle_text.dart, srtAlignmentTag).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace maml {
namespace subs {

// CR LF and lone CR to LF, trailing NULs and blank lines removed, a UTF-8
// byte order mark at the start removed.
std::string normalize_lines(const std::string &s);

// SubRip as Matroska and MP4 carry it: the cue text alone (no index, no
// timing line). Markup is kept as is.
std::string srt_payload_to_text(const uint8_t *data, size_t size);

// WebVTT cue payload (the text lines; settings come separately). Voice and
// class spans (<v Name>, <c.yellow>, <lang en>, <ruby>, timestamps) are
// removed, <i>, <b>, <u> kept, character references decoded (&amp; &lt;
// &gt; &nbsp; &lrm; &rlm; and numeric ones). settings is the cue settings
// line ("line:10% align:start") or empty: a line position in the upper
// half becomes a leading "{\an8}".
std::string webvtt_payload_to_text(const uint8_t *data, size_t size, const std::string &settings);

// 3GPP timed text (mov_text) sample: 16-bit big-endian text length, UTF-8
// text, then boxes. The 'styl' box's bold, italic and underline ranges
// (counted in characters, as FFmpeg's movtextenc writes them) become <b>,
// <i>, <u>. A sample with no text gives "".
std::string movtext_payload_to_text(const uint8_t *data, size_t size);

// The Text field of an ASS dialogue line as libavcodec builds it
// ("ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text").
// Returns the whole input when it has fewer fields.
std::string ass_dialogue_text_field(const std::string &line);

// ASS override text to cue text: {\i1}/{\i0}, {\b1}/{\b0}, {\u1}/{\u0}
// become tags, \N and \n line breaks, \h a space; every other override
// block is dropped, except a leading {\anN} which is kept. Used for the
// text codecs libavcodec converts to ASS (mov_text fallback, MicroDVD,
// SubViewer, SAMI, ...).
std::string ass_text_to_cue_text(const std::string &ass_text);

}  // namespace subs
}  // namespace maml
