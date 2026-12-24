// SPDX-License-Identifier: GPL-2.0-or-later
//
// Tests: the text helpers, the decoder on hand-made packets of every
// text format and on PGS display sets with known pixels, the decoder on
// the ffmpeg-made fixtures (make_sub_fixtures.sh, MAML_SUBS_FIXTURES) for
// SRT, ASS, WebVTT, PGS and DVD in Matroska, DVB in MPEG-TS and mov_text
// in MP4, and the external subtitle loader on files and over HTTP.
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include "check.h"
#include "external_subs.h"
#include "http_server.h"
#include "json.h"
#include "pgs_writer.h"
#include "subtitle_dec.h"
#include "text_cues.h"

using namespace maml;
using Kind = SubtitleCue::Kind;

namespace {

int k(Kind kind)
{
  return static_cast<int>(kind);
}

std::string fixtures()
{
  const char *d = getenv("MAML_SUBS_FIXTURES");
  return d ? d : "";
}

bool have_fixtures()
{
  std::string d = fixtures();
  if (d.empty() || access((d + "/subs_all.mkv").c_str(), R_OK) != 0) {
    fprintf(stderr, "  (no fixtures in MAML_SUBS_FIXTURES; skipped)\n");
    return false;
  }
  return true;
}

// A decoder for a codec with no container: codecpar owned by the test.
struct Dec {
  AVCodecParameters *par = avcodec_parameters_alloc();
  std::unique_ptr<SubtitleDec> dec = create_subtitle_dec();
  int opened = MAML_ERR_INTERNAL;
  explicit Dec(AVCodecID id, int vw = 1920, int vh = 1080, const std::string &extradata = "")
  {
    par->codec_type = AVMEDIA_TYPE_SUBTITLE;
    par->codec_id = id;
    if (!extradata.empty()) {
      par->extradata = static_cast<uint8_t *>(av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE));
      memcpy(par->extradata, extradata.data(), extradata.size());
      par->extradata_size = static_cast<int>(extradata.size());
    }
    SubtitleParams p;
    p.stream_index = 7;
    p.codecpar = par;
    p.time_base = AVRational{1, 1000};
    p.video_width = vw;
    p.video_height = vh;
    opened = dec->open(p, ModuleContext{});
  }
  ~Dec()
  {
    dec->close();
    avcodec_parameters_free(&par);
  }
  // Decodes one payload at pts_ms (time base 1/1000) with duration_ms.
  std::vector<SubtitleCue> decode(const std::vector<uint8_t> &payload, int64_t pts_ms, int64_t duration_ms = 0,
                                  const std::string &webvtt_settings = "")
  {
    AVPacket *pkt = av_packet_alloc();
    av_new_packet(pkt, static_cast<int>(payload.size()));
    if (!payload.empty())
      memcpy(pkt->data, payload.data(), payload.size());
    pkt->pts = pkt->dts = pts_ms;
    pkt->duration = duration_ms;
    if (!webvtt_settings.empty()) {
      uint8_t *sd = av_packet_new_side_data(pkt, AV_PKT_DATA_WEBVTT_SETTINGS, webvtt_settings.size());
      memcpy(sd, webvtt_settings.data(), webvtt_settings.size());
    }
    Packet p;
    p.pkt = pkt;
    p.pts_us = pts_ms * 1000;
    p.dts_us = p.pts_us;
    p.duration_us = duration_ms * 1000;
    p.stream_index = 7;
    std::vector<SubtitleCue> out;
    CHECK_EQ(dec->decode(p, out), kOk);
    av_packet_free(&pkt);
    return out;
  }
  std::vector<SubtitleCue> decode(const std::string &text, int64_t pts_ms, int64_t duration_ms = 0,
                                  const std::string &settings = "")
  {
    return decode(std::vector<uint8_t>(text.begin(), text.end()), pts_ms, duration_ms, settings);
  }
};

const uint8_t *px(const SubtitleCue::Rect &r, int x, int y)
{
  return r.rgba.data() + static_cast<size_t>(y) * r.stride + static_cast<size_t>(x) * 4;
}

bool near(const uint8_t *p, int r, int g, int b, int a, int tol = 2)
{
  return std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol && std::abs(p[3] - a) <= tol;
}

// Decodes every packet of one stream of a file.
std::vector<SubtitleCue> decode_file(const std::string &path, int stream, AVCodecID *codec = nullptr)
{
  std::vector<SubtitleCue> out;
  AVFormatContext *fmt = nullptr;
  if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) {
    check::fail(__FILE__, __LINE__, "cannot open " + path);
    return out;
  }
  avformat_find_stream_info(fmt, nullptr);
  if (stream >= static_cast<int>(fmt->nb_streams)) {
    check::fail(__FILE__, __LINE__, "no stream " + std::to_string(stream) + " in " + path);
    avformat_close_input(&fmt);
    return out;
  }
  AVStream *st = fmt->streams[stream];
  if (codec)
    *codec = st->codecpar->codec_id;
  SubtitleParams sp;
  sp.stream_index = stream;
  sp.codecpar = st->codecpar;
  sp.time_base = st->time_base;
  sp.video_width = 640;
  sp.video_height = 360;
  std::unique_ptr<SubtitleDec> dec = create_subtitle_dec();
  CHECK_EQ(dec->open(sp, ModuleContext{}), kOk);
  av_seek_frame(fmt, -1, 0, AVSEEK_FLAG_BACKWARD);
  AVPacket *pkt = av_packet_alloc();
  while (av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == stream) {
      Packet p;
      p.pkt = pkt;
      p.pts_us = pkt->pts == AV_NOPTS_VALUE ? kNoPts : av_rescale_q(pkt->pts, st->time_base, AVRational{1, 1000000});
      p.duration_us = av_rescale_q(pkt->duration, st->time_base, AVRational{1, 1000000});
      p.stream_index = stream;
      dec->decode(p, out);
    }
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  dec->close();
  avformat_close_input(&fmt);
  return out;
}

int64_t ms(int64_t us)
{
  return us == kNoPts ? -1 : us / 1000;
}

// "start:end" of each cue (-1 for no end), comma separated.
std::string schedule(const std::vector<SubtitleCue> &cues, bool with_end = true)
{
  std::string s;
  for (const SubtitleCue &c : cues) {
    s += (s.empty() ? "" : ",") + std::to_string(ms(c.start_us));
    if (with_end)
      s += ":" + std::to_string(ms(c.end_us));
    if (c.kind == Kind::Clear)
      s += ":clear";
  }
  return s;
}

std::vector<uint8_t> read_file(const std::string &path)
{
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

}  // namespace

// ---------------------------------------------------------------- text helpers

TEST(normalize_lines_trims_and_converts)
{
  CHECK_EQ(subs::normalize_lines("\xEF\xBB\xBF" "a\r\nb\rc\n\n"), std::string("a\nb\nc"));
  CHECK_EQ(subs::normalize_lines(std::string("x\0", 2)), std::string("x"));
}

TEST(webvtt_tags_entities_and_line)
{
  std::string in = "<v Narrator>Hi <i>there</i></v> &amp; <c.yellow>you</c> &lt;3&#33;";
  auto *d = reinterpret_cast<const uint8_t *>(in.data());
  CHECK_EQ(subs::webvtt_payload_to_text(d, in.size(), ""), std::string("Hi <i>there</i> & you <3!"));
  CHECK_EQ(subs::webvtt_payload_to_text(d, in.size(), "line:10%"), std::string("{\\an8}Hi <i>there</i> & you <3!"));
  std::string t = "top";
  auto *td = reinterpret_cast<const uint8_t *>(t.data());
  CHECK_EQ(subs::webvtt_payload_to_text(td, 3, "line:0 align:start"), std::string("{\\an8}top"));
  CHECK_EQ(subs::webvtt_payload_to_text(td, 3, "line:-1"), std::string("top"));
  CHECK_EQ(subs::webvtt_payload_to_text(td, 3, "line:90%"), std::string("top"));
}

TEST(movtext_style_box_to_tags)
{
  // "Bold and ital" with chars 0-4 bold, 9-13 italic.
  std::string text = "Bold and ital";
  std::vector<uint8_t> s = {0, static_cast<uint8_t>(text.size())};
  s.insert(s.end(), text.begin(), text.end());
  std::vector<uint8_t> styl = {0, 0, 0, 34, 's', 't', 'y', 'l', 0, 2,
                               0, 0, 0, 4, 0, 1, 1, 18, 255, 255, 255, 255,
                               0, 9, 0, 13, 0, 1, 2, 18, 255, 255, 255, 255};
  s.insert(s.end(), styl.begin(), styl.end());
  CHECK_EQ(subs::movtext_payload_to_text(s.data(), s.size()), std::string("<b>Bold</b> and <i>ital</i>"));
  std::vector<uint8_t> empty = {0, 0};
  CHECK_EQ(subs::movtext_payload_to_text(empty.data(), empty.size()), std::string());
  // UTF-8: ranges count characters, not bytes.
  std::string u = "\xC3\xA9t\xC3\xA9 x";  // "ete x" with accents
  std::vector<uint8_t> s2 = {0, static_cast<uint8_t>(u.size())};
  s2.insert(s2.end(), u.begin(), u.end());
  std::vector<uint8_t> styl2 = {0, 0, 0, 22, 's', 't', 'y', 'l', 0, 1, 0, 0, 0, 3, 0, 1, 4, 18, 255, 255, 255, 255};
  s2.insert(s2.end(), styl2.begin(), styl2.end());
  CHECK_EQ(subs::movtext_payload_to_text(s2.data(), s2.size()), std::string("<u>\xC3\xA9t\xC3\xA9</u> x"));
}

TEST(ass_text_conversion)
{
  CHECK_EQ(subs::ass_dialogue_text_field("3,0,Default,,0,0,0,,Hello, world"), std::string("Hello, world"));
  CHECK_EQ(subs::ass_text_to_cue_text("{\\an8}{\\i1}Top{\\i0}\\Nline{\\pos(1,2)\\b1} bold"),
           std::string("{\\an8}<i>Top</i>\nline<b> bold</b>"));
  CHECK_EQ(subs::ass_text_to_cue_text("a\\hb{\\u1}c{\\r}d"), std::string("a b<u>c</u>d"));
}

// ---------------------------------------------------------------- decoder, hand-made packets

TEST(decoder_srt)
{
  Dec d(AV_CODEC_ID_SUBRIP);
  CHECK_EQ(d.opened, kOk);
  auto c = d.decode("{\\an8}First <i>cue</i>\r\nline two\r\n", 500, 1000);
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1) {
    CHECK_EQ(k(c[0].kind), k(Kind::Text));
    CHECK_EQ(c[0].start_us, int64_t(500000));
    CHECK_EQ(c[0].end_us, int64_t(1500000));
    CHECK_EQ(c[0].text, std::string("{\\an8}First <i>cue</i>\nline two"));
  }
  // No duration: until the next cue.
  c = d.decode("x", 2000, 0);
  CHECK_EQ(c.size(), size_t(1));
  if (!c.empty())
    CHECK_EQ(c[0].end_us, kNoPts);
}

TEST(decoder_ass_keeps_raw_line)
{
  std::string header = "[Script Info]\nScriptType: v4.00+\n\n[Events]\nFormat: Layer, Start, End, Style, Name, "
                       "MarginL, MarginR, MarginV, Effect, Text\n";
  Dec d(AV_CODEC_ID_ASS, 1920, 1080, header);
  CHECK_EQ(d.opened, kOk);
  std::string line = "4,0,Default,Sign,0,0,0,,{\\an8}Text, with comma";
  auto c = d.decode(line, 1000, 1500);
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1) {
    CHECK_EQ(k(c[0].kind), k(Kind::Ass));
    CHECK_EQ(c[0].text, line);
    CHECK_EQ(c[0].end_us, int64_t(2500000));
  }
}

TEST(decoder_webvtt_with_settings)
{
  Dec d(AV_CODEC_ID_WEBVTT);
  auto c = d.decode("<c.x>Up</c> here", 2000, 1000, "line:10%");
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1)
    CHECK_EQ(c[0].text, std::string("{\\an8}Up here"));
}

TEST(decoder_movtext_and_gap)
{
  Dec d(AV_CODEC_ID_MOV_TEXT);
  std::vector<uint8_t> s = {0, 2, 'h', 'i'};
  auto c = d.decode(s, 100, 900);
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1)
    CHECK_EQ(c[0].text, std::string("hi"));
  // MP4 fills gaps with empty samples: no cue.
  CHECK_EQ(d.decode(std::vector<uint8_t>{0, 0}, 1000, 500).size(), size_t(0));
}

TEST(decoder_lavc_text_fallback_microdvd)
{
  // MicroDVD goes through libavcodec (to ASS) and back to cue text.
  Dec d(AV_CODEC_ID_MICRODVD);
  CHECK_EQ(d.opened, kOk);
  auto c = d.decode("{y:i}Italic|second line", 3000, 1000);
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1) {
    CHECK_EQ(k(c[0].kind), k(Kind::Text));
    // Lower-case {y:i} styles its own line only (MicroDVD rules).
    CHECK_EQ(c[0].text, std::string("<i>Italic</i>\nsecond line"));
    CHECK_EQ(c[0].start_us, int64_t(3000000));
    CHECK_EQ(c[0].end_us, int64_t(4000000));
  }
}

TEST(decoder_unsupported_codec)
{
  Dec d(AV_CODEC_ID_DVB_TELETEXT);  // needs libzvbi, which the box's FFmpeg lacks
  CHECK_EQ(d.opened, MAML_ERR_UNSUPPORTED);
}

TEST(decoder_pgs_pixels_forced_and_clear)
{
  Dec d(AV_CODEC_ID_HDMV_PGS_SUBTITLE, 3840, 2160);
  CHECK_EQ(d.opened, kOk);
  auto track = pgs::fixture_track();
  auto c = d.decode(track[0].set, track[0].ms);
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1) {
    const SubtitleCue &q = c[0];
    CHECK_EQ(k(q.kind), k(Kind::Bitmap));
    CHECK_EQ(q.start_us, int64_t(1000000));
    CHECK_EQ(q.end_us, kNoPts);
    // The canvas is the PCS size, not the video size given at open.
    CHECK_EQ(q.canvas_width, 1920);
    CHECK_EQ(q.canvas_height, 1080);
    CHECK_EQ(q.rects.size(), size_t(2));
    if (q.rects.size() == 2) {
      const SubtitleCue::Rect &a = q.rects[0], &b = q.rects[1];
      CHECK_EQ(a.x, 100);
      CHECK_EQ(a.y, 900);
      CHECK_EQ(a.width, 200);
      CHECK_EQ(a.height, 40);
      CHECK_EQ(a.stride, 800);
      CHECK(a.forced);
      CHECK(!b.forced);
      CHECK(near(px(a, 0, 0), 0, 0, 0, 0, 255) && px(a, 0, 0)[3] == 0);  // index 0: transparent
      CHECK(near(px(a, 1, 0), 0, 0, 0, 255));                            // border: black
      CHECK(near(px(a, 10, 10), 255, 255, 255, 255));                    // fill: white
      CHECK_EQ(b.x, 1500);
      CHECK_EQ(b.width, 100);
      const uint8_t *r = px(b, 50, 10);
      CHECK(r[0] > 200 && r[1] < 40 && r[2] < 40 && r[3] == 255);  // red
    }
  }
  c = d.decode(track[1].set, track[1].ms);
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1) {
    CHECK_EQ(k(c[0].kind), k(Kind::Clear));
    CHECK_EQ(c[0].start_us, int64_t(2000000));
  }
  c = d.decode(track[2].set, track[2].ms);
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1 && c[0].rects.size() == 1) {
    const uint8_t *g = px(c[0].rects[0], 100, 20);
    CHECK(g[1] > 150 && g[0] < 80 && g[2] < 80);  // green
    CHECK_EQ(int(g[3]), 128);                     // straight alpha, not premultiplied
    CHECK(!c[0].rects[0].forced);
  } else {
    check::fail(__FILE__, __LINE__, "third display set did not give one rect");
  }
}

TEST(decoder_pgs_canvas_and_flush)
{
  Dec d(AV_CODEC_ID_HDMV_PGS_SUBTITLE, 1920, 1080);
  auto track = pgs::fixture_track(1280, 720);
  // Half a display set (PCS only), then a seek: flush forgets it.
  pgs::Bytes pcs(track[0].set.begin(), track[0].set.begin() + 3 + ((track[0].set[1] << 8) | track[0].set[2]));
  CHECK_EQ(d.decode(pcs, 1000).size(), size_t(0));
  d.dec->flush();
  auto c = d.decode(track[2].set, track[2].ms);
  CHECK_EQ(c.size(), size_t(1));
  if (c.size() == 1) {
    CHECK_EQ(k(c[0].kind), k(Kind::Bitmap));
    CHECK_EQ(c[0].canvas_width, 1280);
    CHECK_EQ(c[0].canvas_height, 720);
    CHECK_EQ(c[0].rects.size(), size_t(1));
  }
}

// ---------------------------------------------------------------- decoder, fixture files

TEST(fixture_mkv_text_tracks)
{
  if (!have_fixtures())
    return;
  std::string f = fixtures() + "/subs_all.mkv";
  AVCodecID id;
  auto srt = decode_file(f, 2, &id);
  CHECK_EQ(int(id), int(AV_CODEC_ID_SUBRIP));
  CHECK_EQ(schedule(srt), std::string("500:1500,2000:3000,4000:5500"));
  if (srt.size() == 3) {
    CHECK_EQ(srt[0].text, std::string("First <i>cue</i>"));
    CHECK_EQ(srt[1].text, std::string("{\\an8}<b>Second</b> cue\nline two"));
    CHECK_EQ(srt[2].text, std::string("Third & last"));
  }
  auto ass = decode_file(f, 3, &id);
  CHECK_EQ(int(id), int(AV_CODEC_ID_ASS));
  CHECK_EQ(schedule(ass), std::string("500:1500,2000:3000,4000:5500"));
  if (ass.size() == 3) {
    CHECK_EQ(k(ass[0].kind), k(Kind::Ass));
    CHECK_EQ(subs::ass_dialogue_text_field(ass[0].text), std::string("First {\\i1}cue{\\i0}"));
    CHECK_EQ(subs::ass_dialogue_text_field(ass[2].text), std::string("Third, with a comma"));
    CHECK(ass[2].text.find(",1,Default,Sign,") != std::string::npos);  // layer 1, name Sign
  }
  auto vtt = decode_file(f, 4, &id);
  CHECK_EQ(int(id), int(AV_CODEC_ID_WEBVTT));
  CHECK_EQ(schedule(vtt), std::string("500:1500,2000:3000,4000:5500"));
  if (vtt.size() == 3) {
    CHECK_EQ(vtt[0].text, std::string("First <i>cue</i>"));
    CHECK_EQ(vtt[1].text, std::string("{\\an8}Second cue & more"));
    CHECK_EQ(vtt[2].text, std::string("Third <3"));
  }
}

TEST(fixture_mkv_pgs_and_dvd)
{
  if (!have_fixtures())
    return;
  std::string f = fixtures() + "/subs_all.mkv";
  AVCodecID id;
  auto pgs = decode_file(f, 5, &id);
  CHECK_EQ(int(id), int(AV_CODEC_ID_HDMV_PGS_SUBTITLE));
  CHECK_EQ(schedule(pgs, false), std::string("1000,2000:clear,3000,4500:clear"));
  if (pgs.size() == 4) {
    CHECK_EQ(pgs[0].rects.size(), size_t(2));
    CHECK_EQ(pgs[0].canvas_width, 1920);
    CHECK(pgs[0].rects.size() == 2 && pgs[0].rects[0].forced && !pgs[0].rects[1].forced);
  }
  auto dvd = decode_file(f, 6, &id);
  CHECK_EQ(int(id), int(AV_CODEC_ID_DVD_SUBTITLE));
  // FFmpeg's dvdsub encoder gives each subpicture its end from the next
  // source event; a clear in the source becomes that end, not a cue.
  std::string s = schedule(dvd);
  fprintf(stderr, "  dvd schedule %s\n", s.c_str());
  CHECK(!dvd.empty());
  int shows = 0;
  for (const SubtitleCue &c : dvd) {
    if (c.kind != Kind::Bitmap)
      continue;
    shows++;
    CHECK(c.canvas_width > 0 && c.canvas_height > 0);
    for (const SubtitleCue::Rect &r : c.rects)
      CHECK(r.width > 0 && r.height > 0 && r.rgba.size() == size_t(r.stride) * r.height);
  }
  CHECK(shows >= 2);
  if (!dvd.empty())
    CHECK_EQ(ms(dvd[0].start_us), int64_t(1000));
}

TEST(fixture_dvb_ts)
{
  if (!have_fixtures())
    return;
  AVCodecID id;
  auto dvb = decode_file(fixtures() + "/subs_dvb.ts", 2, &id);
  CHECK_EQ(int(id), int(AV_CODEC_ID_DVB_SUBTITLE));
  std::string s = schedule(dvb);
  fprintf(stderr, "  dvb schedule %s\n", s.c_str());
  int shows = 0;
  for (const SubtitleCue &c : dvb) {
    if (c.kind != Kind::Bitmap)
      continue;
    shows++;
    CHECK(c.canvas_width > 0 && c.canvas_height > 0);
    CHECK(!c.rects.empty());
  }
  CHECK(shows >= 2);
  // The shows start at 1000 and 3000 ms of the source (MPEG-TS starts at
  // 1.4 s by default, so compare differences).
  std::vector<int64_t> starts;
  for (const SubtitleCue &c : dvb)
    if (c.kind == Kind::Bitmap)
      starts.push_back(ms(c.start_us));
  if (starts.size() >= 2)
    CHECK_EQ(starts[1] - starts[0], int64_t(2000));
}

TEST(fixture_mp4_movtext)
{
  if (!have_fixtures())
    return;
  AVCodecID id;
  auto mt = decode_file(fixtures() + "/subs_movtext.mp4", 2, &id);
  CHECK_EQ(int(id), int(AV_CODEC_ID_MOV_TEXT));
  CHECK_EQ(schedule(mt), std::string("500:1500,2000:3000,4000:5500"));
  if (mt.size() == 3) {
    CHECK_EQ(mt[0].text, std::string("First <i>cue</i>"));
    // mov_text has no position: FFmpeg's encoder drops {\an8}.
    CHECK_EQ(mt[1].text, std::string("<b>Second</b> cue\nline two"));
    CHECK_EQ(mt[2].text, std::string("Third & last"));
  }
}

// ---------------------------------------------------------------- external subtitles

TEST(external_options_parse)
{
  JsonValue v;
  CHECK(json_parse("[{\"url\":\"http://x/Stream.srt\",\"language\":\"eng\",\"title\":\"SDH\",\"forced\":true,"
                   "\"hearing_impaired\":true},{\"url\":\"/a.sup\",\"format\":\"sup\",\"default\":true}]",
                   v));
  std::vector<ExternalSubtitleSpec> s;
  std::string err;
  CHECK(parse_external_subtitles(&v, s, &err));
  CHECK_EQ(s.size(), size_t(2));
  if (s.size() == 2) {
    CHECK_EQ(s[0].language, std::string("eng"));
    CHECK(s[0].forced && s[0].hearing_impaired && !s[0].is_default);
    CHECK_EQ(s[1].format, std::string("sup"));
    CHECK(s[1].is_default);
  }
  CHECK(parse_external_subtitles(nullptr, s, &err) && s.empty());
  JsonValue bad;
  CHECK(json_parse("[{\"language\":\"eng\"}]", bad));
  CHECK(!parse_external_subtitles(&bad, s, &err));
}

TEST(external_srt_file_pump_seek_offset)
{
  if (!have_fixtures())
    return;
  ExternalSubtitleTrack t;
  ExternalSubtitleSpec spec;
  spec.url = fixtures() + "/subs.srt";
  spec.language = "eng";
  CHECK_EQ(t.load(spec, "", 5000, 0), kOk);
  TrackInfo info = t.info(9);
  CHECK_EQ(info.index, 9);
  CHECK_EQ(info.codec, std::string("subrip"));
  CHECK_EQ(info.language, std::string("eng"));
  CHECK(!info.bitmap);
  CHECK_EQ(t.start(0, 1920, 1080, ModuleContext{}), kOk);
  std::vector<SubtitleCue> out;
  t.pump(1000000, out);  // up to 1 s: the first cue only
  CHECK_EQ(schedule(out), std::string("500:1500"));
  out.clear();
  t.pump(10000000, out);
  CHECK_EQ(schedule(out), std::string("2000:3000,4000:5500"));
  if (out.size() == 2)
    CHECK_EQ(out[0].text, std::string("{\\an8}<b>Second</b> cue\nline two"));
  // Seek into the second cue: it is on screen, so it comes again first.
  out.clear();
  t.seek(2500000);
  t.pump(2500000, out);
  CHECK_EQ(schedule(out), std::string("2000:3000"));
  // Seek between cues: nothing until the next start.
  out.clear();
  t.seek(3500000);
  t.pump(3500000, out);
  CHECK_EQ(out.size(), size_t(0));
  t.pump(4000000, out);
  CHECK_EQ(schedule(out), std::string("4000:5500"));
  t.stop();

  // The title's container starts at 1.4 s: cues move with it.
  ExternalSubtitleTrack o;
  CHECK_EQ(o.load(spec, "", 5000, 1400000), kOk);
  CHECK_EQ(o.start(0, 1920, 1080, ModuleContext{}), kOk);
  out.clear();
  o.pump(INT64_MAX / 2, out);
  CHECK_EQ(schedule(out), std::string("1900:2900,3400:4400,5400:6900"));
}

TEST(external_vtt_and_ass_files)
{
  if (!have_fixtures())
    return;
  ExternalSubtitleTrack v;
  ExternalSubtitleSpec spec;
  spec.url = "file:" + fixtures() + "/subs.vtt";
  CHECK_EQ(v.load(spec, "", 5000, 0), kOk);
  CHECK_EQ(v.info(0).codec, std::string("webvtt"));
  CHECK_EQ(v.start(0, 1920, 1080, ModuleContext{}), kOk);
  std::vector<SubtitleCue> out;
  v.pump(INT64_MAX / 2, out);
  CHECK_EQ(schedule(out), std::string("500:1500,2000:3000,4000:5500"));
  if (out.size() == 3) {
    CHECK_EQ(out[0].text, std::string("First <i>cue</i>"));
    CHECK_EQ(out[1].text, std::string("{\\an8}Second cue & more"));
  }

  ExternalSubtitleTrack a;
  spec.url = fixtures() + "/subs.ass";
  CHECK_EQ(a.load(spec, "", 5000, 0), kOk);
  CHECK(a.ass_header().find("[V4+ Styles]") != std::string::npos);
  CHECK_EQ(a.start(0, 1920, 1080, ModuleContext{}), kOk);
  out.clear();
  a.pump(INT64_MAX / 2, out);
  CHECK_EQ(schedule(out), std::string("500:1500,2000:3000,4000:5500"));
  if (out.size() == 3) {
    CHECK_EQ(k(out[1].kind), k(Kind::Ass));
    CHECK_EQ(subs::ass_dialogue_text_field(out[1].text), std::string("{\\an8}Second\\Nline two"));
  }
}

TEST(external_sup_file_and_seek)
{
  if (!have_fixtures())
    return;
  ExternalSubtitleTrack t;
  ExternalSubtitleSpec spec;
  spec.url = fixtures() + "/pgs.sup";
  spec.forced = true;
  CHECK_EQ(t.load(spec, "", 5000, 0), kOk);
  TrackInfo info = t.info(3);
  CHECK(info.bitmap);
  CHECK(info.forced);
  CHECK_EQ(info.codec, std::string("hdmv_pgs_subtitle"));
  CHECK_EQ(t.start(0, 3840, 2160, ModuleContext{}), kOk);
  std::vector<SubtitleCue> out;
  t.pump(INT64_MAX / 2, out);
  CHECK_EQ(schedule(out, false), std::string("1000,2000:clear,3000,4500:clear"));
  if (out.size() == 4) {
    CHECK_EQ(out[0].rects.size(), size_t(2));
    CHECK_EQ(out[0].canvas_width, 1920);
  }
  // Seek into the second show: it is decoded again from its PCS.
  out.clear();
  t.seek(3500000);
  t.pump(3500000, out);
  CHECK_EQ(schedule(out, false), std::string("3000"));
  out.clear();
  t.pump(5000000, out);
  CHECK_EQ(schedule(out, false), std::string("4500:clear"));
  // Seek before everything: the first show comes when it is due.
  out.clear();
  t.seek(0);
  t.pump(500000, out);
  CHECK_EQ(out.size(), size_t(0));
  t.pump(1000000, out);
  CHECK_EQ(schedule(out, false), std::string("1000"));
}

TEST(external_over_http_with_header)
{
  if (!have_fixtures())
    return;
  TestHttpServer srv(read_file(fixtures() + "/subs.srt"), "X-Emby-Token", "secret-token");
  ExternalSubtitleSpec spec;
  // Jellyfin's sidecar URL shape, with a query string after the extension.
  spec.url = "http://127.0.0.1:" + std::to_string(srv.port()) + "/Videos/1/2/Subtitles/3/0/Stream.srt?x=1";
  ExternalSubtitleTrack t;
  CHECK_EQ(t.load(spec, "X-Emby-Token: secret-token\r\n", 5000, 0), kOk);
  CHECK_EQ(t.packet_count(), size_t(3));
  ExternalSubtitleTrack no;
  CHECK_EQ(no.load(spec, "", 5000, 0), MAML_ERR_IO);  // 401 without the header
  ExternalSubtitleSpec missing;
  missing.url = fixtures() + "/does-not-exist.srt";
  CHECK_EQ(no.load(missing, "", 5000, 0), MAML_ERR_IO);
}

CHECK_MAIN()
