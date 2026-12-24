// SPDX-License-Identifier: GPL-2.0-or-later
//
// Unit tests of the core pieces that need no media: JSON, redaction,
// options and headers, the state machine, the packet queue.
#include <thread>

extern "C" {
#include <libavcodec/packet.h>
}

#include "check.h"
#include "json.h"
#include "log.h"
#include "options.h"
#include "packet_queue.h"
#include "state.h"

using namespace maml;

TEST(json_writer_escapes)
{
  std::string s = JsonObject()
                      .add("type", "x\"y\\z\n")
                      .add("n", static_cast<int64_t>(-5))
                      .add("d", 23.976023976)
                      .add("b", true)
                      .add("c", "\x01")
                      .add_null("z")
                      .str();
  CHECK_EQ(s, std::string("{\"type\":\"x\\\"y\\\\z\\n\",\"n\":-5,\"d\":23.97602398,\"b\":true,\"c\":\"\\u0001\",\"z\":null}"));
}

TEST(json_reader_roundtrip)
{
  JsonValue v;
  std::string err;
  CHECK(json_parse(" {\"a\": [1, 2.5, -3e2], \"s\": \"\\u00e9\\ud83d\\ude00\\n\", \"t\": true, \"n\": null, "
                   "\"o\": {\"k\": \"v\"}} ",
                   v, &err));
  CHECK(v.is_object());
  const JsonValue *a = v.get("a");
  CHECK(a && a->type == JsonValue::Type::Array && a->arr.size() == 3);
  if (a && a->arr.size() == 3) {
    CHECK_EQ(a->arr[1].num, 2.5);
    CHECK_EQ(a->arr[2].num, -300.0);
  }
  CHECK_EQ(v.get_string("s", ""), std::string("\xc3\xa9\xf0\x9f\x98\x80\n"));
  CHECK(v.get_bool("t", false));
  CHECK_EQ(v.get("o")->get_string("k", ""), std::string("v"));
  CHECK(!json_parse("{\"a\":}", v, &err));
  CHECK(!json_parse("{\"a\":1} x", v, &err));
  CHECK(!json_parse("[1,2", v, &err));
  CHECK(json_parse("   ", v, &err) && v.type == JsonValue::Type::Null);
}

TEST(redact_urls_and_headers)
{
  CHECK_EQ(redact_url("http://jf:8096/Videos/abc/stream?static=true&api_key=0123abcd&MediaSourceId=x"),
           std::string("http://jf:8096/Videos/abc/stream?static=true&api_key=REDACTED&MediaSourceId=x"));
  CHECK_EQ(redact_url("https://user:pw@host/x?ApiKey=zz"), std::string("https://REDACTED@host/x?ApiKey=REDACTED"));
  CHECK_EQ(redact_text("headers: X-Emby-Token: abcdef\r\nAccept: */*\r\n"),
           std::string("headers: X-Emby-Token: REDACTED\r\nAccept: */*\r\n"));
  CHECK_EQ(redact_text("Authorization: MediaBrowser Client=\"x\", Token=\"t0k\"\n"),
           std::string("Authorization: REDACTED\n"));
  CHECK_EQ(redact_text("{\"X-Emby-Token\": \"secret\", \"Other\": \"keep\"}"),
           std::string("{\"X-Emby-Token\": REDACTED, \"Other\": \"keep\"}"));
  CHECK_EQ(redact_text("Opening 'http://h/a?api_key=k&x=1' for reading"),
           std::string("Opening 'http://h/a?api_key=REDACTED&x=1' for reading"));
  // Not a key on its own: "mytoken=" is not redacted, "token=" is.
  CHECK_EQ(redact_text("mytoken=1 token=2"), std::string("mytoken=1 token=REDACTED"));
  CHECK(is_secret_header("x-emby-token"));
  CHECK(!is_secret_header("Accept"));
}

TEST(options_parse)
{
  PlayerOptions o;
  std::string err;
  CHECK(parse_options("", o, &err));
  CHECK_EQ(o.audio_index, -1);
  CHECK(o.autoplay);
  CHECK(parse_options("{\"audio\": 3, \"subtitle\": 5, \"dv\": \"mel\", \"autoplay\": false, "
                      "\"passthrough\": [\"truehd\", \"eac3\"], \"menu_mode\": \"1080p60hz\", \"standalone\": true}",
                      o, &err));
  CHECK_EQ(o.audio_index, 3);
  CHECK_EQ(o.subtitle_index, 5);
  CHECK(o.dv == DvPolicy::Mel);
  CHECK(!o.autoplay);
  CHECK(o.passthrough.truehd && o.passthrough.eac3 && !o.passthrough.ac3 && !o.passthrough.dts);
  CHECK_EQ(o.menu_mode, std::string("1080p60hz"));
  CHECK(o.standalone);
  PlayerOptions bad;
  CHECK(!parse_options("{\"audio\": \"x\"}", bad, &err));
  CHECK(!parse_options("{\"dv\": \"maybe\"}", bad, &err));
  CHECK(!parse_options("[1]", bad, &err));
}

TEST(headers_parse)
{
  HeaderList h;
  std::string err;
  CHECK(parse_headers("{\"X-Emby-Token\": \"abc\", \"X-Num\": 5}", h, &err));
  CHECK_EQ(h.size(), static_cast<size_t>(2));
  CHECK_EQ(headers_to_http(h), std::string("X-Emby-Token: abc\r\nX-Num: 5\r\n"));
  CHECK_EQ(headers_for_log(h), std::string("X-Emby-Token: REDACTED, X-Num: 5"));
  CHECK(!parse_headers("{\"A\": \"x\\r\\nEvil: 1\"}", h, &err));
  CHECK(!parse_headers("{\"A:B\": \"x\"}", h, &err));
  CHECK(parse_headers("null", h, &err) && h.empty());
}

TEST(state_machine)
{
  StateMachine sm;
  CHECK(sm.state() == State::Idle);
  CHECK(!sm.go(State::Playing));
  CHECK(sm.go(State::Opening));
  CHECK(sm.go(State::Buffering));
  CHECK(sm.go(State::Playing));
  CHECK(sm.go(State::Paused));
  CHECK(!sm.go(State::Paused));
  CHECK(sm.go(State::Buffering));  // seek while paused
  sm.set_want_play(false);
  CHECK(sm.resume_target() == State::Paused);
  CHECK(sm.go(State::Paused));
  CHECK(sm.go(State::Playing));
  CHECK(sm.go(State::Ended));
  CHECK(!sm.go(State::Playing));   // play after the end goes through a seek
  CHECK(sm.go(State::Buffering));
  CHECK(sm.go(State::Error));
  CHECK(!sm.go(State::Playing));
  CHECK(sm.go(State::Ended));      // stop after an error
  CHECK(sm.go(State::Idle));
  CHECK(StateMachine::accepts(Command::Stop, State::Idle));
  CHECK(!StateMachine::accepts(Command::Play, State::Idle));
  CHECK(!StateMachine::accepts(Command::Seek, State::Error));
  CHECK(StateMachine::accepts(Command::Seek, State::Ended));
  CHECK_EQ(std::string(state_name(State::Buffering)), std::string("buffering"));
}

static Packet make_packet(int64_t pts_us, int size)
{
  Packet p;
  p.pkt = av_packet_alloc();
  av_new_packet(p.pkt, size);
  p.pts_us = p.dts_us = pts_us;
  p.duration_us = 40000;
  return p;
}

TEST(packet_queue_basics)
{
  PacketQueue q;
  int spaces = 0;
  q.set_on_space([&] { spaces++; });
  for (int i = 0; i < 10; i++)
    q.push(make_packet(i * 40000, 100));
  CHECK_EQ(q.count(), static_cast<size_t>(10));
  CHECK_EQ(q.bytes(), static_cast<size_t>(1000));
  CHECK_EQ(q.duration_us(), static_cast<int64_t>(400000));
  Packet p;
  CHECK(q.pop(p, 0));
  CHECK_EQ(p.pts_us, static_cast<int64_t>(0));
  CHECK_EQ(p.serial, 0);
  av_packet_free(&p.pkt);
  CHECK_EQ(q.duration_us(), static_cast<int64_t>(360000));
  CHECK_EQ(spaces, 1);
  int s = q.flush();
  CHECK_EQ(s, 1);
  CHECK(q.empty());
  CHECK_EQ(q.bytes(), static_cast<size_t>(0));
  CHECK_EQ(q.last_pts_us(), kNoPts);
  q.push(make_packet(5, 10));
  CHECK(q.pop(p, 0));
  CHECK_EQ(p.serial, 1);
  av_packet_free(&p.pkt);
  q.set_eof();
  CHECK(q.eof() && q.empty());
  q.flush();
  CHECK(!q.eof());
}

TEST(packet_queue_wait_and_abort)
{
  PacketQueue q;
  Packet p;
  int64_t t0 = mono_us();
  CHECK(!q.pop(p, 30));
  CHECK(mono_us() - t0 >= 25000);
  std::thread t([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    q.push(make_packet(1, 1));
  });
  CHECK(q.pop(p, 2000));
  av_packet_free(&p.pkt);
  t.join();
  std::thread t2([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    q.abort();
  });
  t0 = mono_us();
  CHECK(!q.pop(p, 2000));
  CHECK(mono_us() - t0 < 1000000);
  t2.join();
  q.push(make_packet(2, 1));
  CHECK(!q.pop(p, 0));  // still aborted
  q.reset_abort();
  CHECK(q.pop(p, 0));
  av_packet_free(&p.pkt);
}

CHECK_MAIN()
