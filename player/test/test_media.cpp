// SPDX-License-Identifier: GPL-2.0-or-later
//
// Demux and the C API on the ffmpeg-made clips of test/media/make_media.sh
// (real HEVC/AVC/AV1 and real TrueHD, E-AC-3, DTS, AAC, AC-3, SRT, ASS and
// PGS), in MAML_TEST_MEDIA_DIR. Exits 77 (ctest: skipped) when the clips are
// not there.
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
}

#include "check.h"
#include "common.h"
#include "demuxer.h"
#include "http_server.h"
#include "json.h"
#include "moonfin_aml.h"

using namespace maml;

static std::string dir()
{
  const char *d = getenv("MAML_TEST_MEDIA_DIR");
  return d && *d ? d : "/out/media/video";
}

static std::string clip(const char *name)
{
  return dir() + "/" + name;
}

static bool exists(const std::string &p)
{
  struct stat st;
  return stat(p.c_str(), &st) == 0;
}

static int open_file(Demuxer &d, const std::string &path)
{
  Demuxer::Config cfg;
  cfg.url = path;
  return d.open(cfg);
}

// Splits a length-prefixed (4 bytes) HEVC access unit into NAL types.
static std::vector<int> nal_types(const AVPacket *p)
{
  std::vector<int> t;
  for (int i = 0; i + 4 <= p->size;) {
    uint32_t n = (uint32_t(p->data[i]) << 24) | (uint32_t(p->data[i + 1]) << 16) | (uint32_t(p->data[i + 2]) << 8) |
                 p->data[i + 3];
    i += 4;
    if (n == 0 || i + static_cast<int>(n) > p->size)
      return {};
    t.push_back((p->data[i] >> 1) & 0x3f);
    i += static_cast<int>(n);
  }
  return t;
}

TEST(media_dv_p7_header)
{
  Demuxer d;
  int64_t t0 = mono_us();
  CHECK_EQ(open_file(d, clip("dv_p7_fel.mkv")), kOk);
  int64_t took = mono_us() - t0;
  CHECK(took < 200000);  // header only
  CHECK(!d.probed());
  CHECK_EQ(d.video_index(), 0);
  CHECK(d.duration_ms() >= 6000 && d.duration_ms() <= 6100);
  CHECK_EQ(d.tracks().size(), static_cast<size_t>(8));
  VideoInfo v = d.video_info();
  CHECK_EQ(v.codec, std::string("hevc"));
  CHECK_EQ(v.profile, std::string("Main 10"));
  CHECK_EQ(v.bit_depth, 10);
  CHECK_EQ(v.width, 1920);
  CHECK_EQ(v.height, 1080);
  CHECK_EQ(v.frame_rate.num, 24000);
  CHECK_EQ(v.frame_rate.den, 1001);
  CHECK(v.dv.present);
  CHECK_EQ(v.dv.profile, 7);
  CHECK_EQ(v.dv.level, 6);
  CHECK(v.dv.rpu_present && v.dv.el_present && v.dv.bl_present);
  CHECK_EQ(v.dv.bl_compat_id, 6);
  CHECK(v.fel);
  CHECK(v.hdr == HdrType::DolbyVision);
  CHECK_EQ(v.color_trc, std::string("smpte2084"));
  CHECK_EQ(v.color_primaries, std::string("bt2020"));

  CHECK_EQ(d.default_audio_index(), 1);
  const char *codecs[] = {"hevc", "truehd", "eac3", "dts", "aac", "subrip", "ass", "hdmv_pgs_subtitle"};
  for (int i = 0; i < 8; i++) {
    const TrackInfo *t = d.track(i);
    CHECK(t != nullptr);
    if (t)
      CHECK_EQ(t->codec, std::string(codecs[i]));
  }
  CHECK(d.track(0) && d.track(0)->profile == "Main 10");
  CHECK(d.track(1) && d.track(1)->channels == 6 && d.track(1)->sample_rate == 48000 && d.track(1)->is_default);
  CHECK(d.track(2) && d.track(2)->commentary && d.track(2)->title == "Commentary");
  CHECK(d.track(3) && d.track(3)->language == "ger");
  CHECK(d.track(4) && d.track(4)->channels == 2);
  CHECK(d.track(6) && d.track(6)->forced && !d.track(6)->bitmap && d.track(6)->title == "Signs");
  CHECK(d.track(7) && d.track(7)->forced && d.track(7)->bitmap && d.track(7)->language == "fre");
}

TEST(media_dv_p7_nal_layout_and_eof)
{
  // Every video packet keeps BL slices, then NAL 63 (EL), then NAL 62
  // (RPU) last: the demuxer hands them over untouched.
  Demuxer d;
  CHECK_EQ(open_file(d, clip("dv_p7_fel.mkv")), kOk);
  d.select(-1, -1);
  int frames = 0, good = 0, keys = 0;
  for (;;) {
    Packet p;
    int r = d.read(p);
    if (r != 0) {
      CHECK_EQ(r, AVERROR_EOF);
      break;
    }
    CHECK_EQ(p.stream_index, 0);
    std::vector<int> t = nal_types(p.pkt);
    if (t.size() >= 3 && t[t.size() - 1] == 62 && t[t.size() - 2] == 63 && t[0] < 63)
      good++;
    frames++;
    keys += p.keyframe;
    av_packet_free(&p.pkt);
  }
  CHECK_EQ(frames, 144);
  CHECK_EQ(good, 144);
  CHECK_EQ(keys, 6);
}

TEST(media_seek_on_video_index)
{
  Demuxer d;
  CHECK_EQ(open_file(d, clip("dv_p7_fel.mkv")), kOk);
  d.select(1, 5);
  CHECK_EQ(d.seek_ms(3500), kOk);
  // The first video packet after the seek is the key frame at or before
  // 3.5 s (key frames every 24 frames: 3.003 s).
  int64_t first_video = kNoPts;
  bool key = false;
  for (int i = 0; i < 50 && first_video == kNoPts; i++) {
    Packet p;
    if (d.read(p) != 0)
      break;
    if (p.stream_index == 0) {
      first_video = p.pts_us;
      key = p.keyframe;
    }
    av_packet_free(&p.pkt);
  }
  CHECK(key);
  CHECK(first_video >= 3000000 && first_video <= 3010000);
}

TEST(media_dts_profile_probe)
{
  // DTS in Matroska has no profile in the header: selecting it runs the
  // short probe of that track only, and the read position is then reset.
  Demuxer d;
  CHECK_EQ(open_file(d, clip("dv_p7_fel.mkv")), kOk);
  CHECK(d.track(3) && d.track(3)->profile.empty());
  int64_t t0 = mono_us();
  CHECK_EQ(d.ensure_audio_profile(3), kOk);
  CHECK(mono_us() - t0 < 2000000);
  CHECK(d.probed());
  CHECK(d.track(3) && d.track(3)->profile == "DTS");
  // Other tracks are untouched by it.
  CHECK(d.track(1) && d.track(1)->profile.empty());
  CHECK_EQ(d.ensure_audio_profile(1), kOk);  // TrueHD: no probe needed
  d.select(3, -1);
  CHECK_EQ(d.seek_ms(0), kOk);
  Packet p;
  CHECK_EQ(d.read(p), 0);
  CHECK(p.pts_us != kNoPts && p.pts_us < 100000);
  av_packet_free(&p.pkt);
}

TEST(media_annexb_elementary_stream)
{
  // Raw Annex B has no header: the short video probe runs.
  Demuxer d;
  CHECK_EQ(open_file(d, clip("hevc_main10.hevc")), kOk);
  CHECK(d.probed());
  CHECK_EQ(d.video_index(), 0);
  VideoInfo v = d.video_info();
  CHECK_EQ(v.codec, std::string("hevc"));
  CHECK_EQ(v.width, 1920);
  CHECK_EQ(v.height, 1080);
  CHECK_EQ(v.bit_depth, 10);
  CHECK_EQ(v.dv.profile, 0);
  Packet p;
  CHECK_EQ(d.read(p), 0);
  CHECK(p.pkt && p.pkt->size > 4);
  if (p.pkt && p.pkt->size > 4)
    CHECK(p.pkt->data[0] == 0 && p.pkt->data[1] == 0 && (p.pkt->data[2] == 1 || (p.pkt->data[2] == 0 && p.pkt->data[3] == 1)));
  av_packet_free(&p.pkt);
}

TEST(media_other_containers_and_codecs)
{
  struct Expect {
    const char *file, *vcodec, *vprofile, *acodec, *hdr;
    int width, depth, frame_num;
  } cases[] = {
      {"hevc_main10_hdr10.mkv", "hevc", "Main 10", "truehd", "hdr10", 1920, 10, 24000},
      {"avc_high_sdr.mkv", "h264", "High", "ac3", "sdr", 1280, 8, 24},
      {"av1_10bit_hdr10.mkv", "av1", "", "aac", "hdr10", 1280, 10, 24000},
      {"hevc_eac3.mp4", "hevc", "Main 10", "eac3", "hdr10", 1920, 10, 24000},
  };
  for (const Expect &e : cases) {
    Demuxer d;
    CHECK_EQ(open_file(d, clip(e.file)), kOk);
    if (!d.is_open())
      continue;
    VideoInfo v = d.video_info();
    CHECK_EQ(v.codec, std::string(e.vcodec));
    if (*e.vprofile)
      CHECK_EQ(v.profile, std::string(e.vprofile));
    CHECK_EQ(std::string(hdr_type_name(v.hdr)), std::string(e.hdr));
    CHECK_EQ(v.width, e.width);
    if (e.depth == 10 && v.codec != "av1")  // AV1's depth is in the sequence header, not read without a probe
      CHECK_EQ(v.bit_depth, e.depth);
    CHECK(v.frame_rate.den > 0 && std::abs(av_q2d(v.frame_rate) - (e.frame_num == 24 ? 24.0 : 24000.0 / 1001)) < 0.001);
    const TrackInfo *a = d.track(d.default_audio_index());
    CHECK(a && a->codec == e.acodec);
    if (!(a && a->codec == e.acodec))
      fprintf(stderr, "  %s: default audio %s\n", e.file, a ? a->codec.c_str() : "none");
    CHECK_EQ(v.dv.profile, 0);
    CHECK(d.duration_ms() >= 5900 && d.duration_ms() <= 6200);
    if (check::failures())
      fprintf(stderr, "  after %s: duration %lld ms, profile %s, hdr %s, rate %d/%d, probed %d\n", e.file,
              static_cast<long long>(d.duration_ms()), v.profile.c_str(), hdr_type_name(v.hdr), v.frame_rate.num,
              v.frame_rate.den, d.probed());
  }
}

TEST(media_http_with_token)
{
  std::ifstream f(clip("dv_p7_fel.mkv"), std::ios::binary);
  std::vector<uint8_t> body((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  CHECK(body.size() > 100000);
  TestHttpServer server(body, "X-Emby-Token", "tok123");
  std::string url = "http://127.0.0.1:" + std::to_string(server.port()) +
                    "/Videos/0123/stream.mkv?static=true&api_key=tok123";
  Demuxer d;
  Demuxer::Config cfg;
  cfg.url = url;
  cfg.headers = {{"X-Emby-Token", "tok123"}};
  cfg.network_timeout_ms = 5000;
  CHECK_EQ(d.open(cfg), kOk);
  CHECK(d.is_network());
  CHECK_EQ(d.video_info().dv.profile, 7);
  CHECK_EQ(d.tracks().size(), static_cast<size_t>(8));
  CHECK_EQ(d.seek_ms(4200), kOk);
  Packet p;
  int64_t first_video = kNoPts;
  for (int i = 0; i < 50 && first_video == kNoPts; i++) {
    if (d.read(p) != 0)
      break;
    if (p.stream_index == 0)
      first_video = p.pts_us;
    av_packet_free(&p.pkt);
  }
  CHECK(first_video >= 4000000 && first_video <= 4200000);
  CHECK(server.ranged() >= 1);
}

namespace {
struct Events {
  std::mutex m;
  std::condition_variable cv;
  std::vector<JsonValue> ev;
  static void cb(void *u, const char *json)
  {
    auto *e = static_cast<Events *>(u);
    JsonValue v;
    json_parse(json, v);
    if (v.get_string("type", "") == "subtitle_bitmap" && v.get_int("buffer", 0))
      maml_free(reinterpret_cast<void *>(static_cast<uintptr_t>(v.get_int("buffer", 0))));
    std::lock_guard<std::mutex> l(e->m);
    e->ev.push_back(std::move(v));
    e->cv.notify_all();
  }
  template <typename P>
  bool wait(P pred, int ms)
  {
    std::unique_lock<std::mutex> l(m);
    return cv.wait_for(l, std::chrono::milliseconds(ms), [&] {
      for (const JsonValue &v : ev)
        if (pred(v))
          return true;
      return false;
    });
  }
  JsonValue first(const std::string &type)
  {
    std::lock_guard<std::mutex> l(m);
    for (const JsonValue &v : ev)
      if (v.get_string("type", "") == type)
        return v;
    return JsonValue();
  }
};
}  // namespace

TEST(media_api_plays_dv_clip)
{
  Events e;
  maml_player *p = maml_create(-1, &Events::cb, &e);
  CHECK_EQ(maml_open(p, clip("dv_p7_fel.mkv").c_str(), nullptr, 0, "{\"subtitle\": 5, \"audio\": 3}"), MAML_OK);
  CHECK(e.wait([](const JsonValue &v) { return v.get_string("state", "") == "playing"; }, 5000));
  JsonValue v = e.first("video");
  CHECK_EQ(v.get_int("dv_profile", 0), static_cast<int64_t>(7));
  CHECK(v.get_bool("el_present", false));
  CHECK(v.get_bool("fel", false));
  CHECK_EQ(v.get_string("hdr_type", ""), std::string("dolby_vision"));
  JsonValue t = e.first("tracks");
  const JsonValue *sel = t.get("selected");
  CHECK(sel && sel->get_int("audio", -1) == 3 && sel->get_int("subtitle", -1) == 5);
  const JsonValue *audio = t.get("audio");
  CHECK(audio && audio->arr.size() == 4);
  if (audio && audio->arr.size() == 4)
    CHECK_EQ(audio->arr[2].get_string("profile", ""), std::string("DTS"));
  CHECK(e.wait([](const JsonValue &x) {
          return x.get_string("type", "") == "subtitle_text" && x.get_string("text", "") == "First cue";
        }, 3000));
  CHECK(e.wait([](const JsonValue &x) { return x.get_string("reason", "") == "eof"; }, 10000));
  maml_destroy(p);
}

TEST(media_api_switch_to_dts_mid_play)
{
  // The DTS profile probe runs while the demux thread is parked for the
  // switch; the switch must complete (tracks event with the DTS selected).
  Events e;
  maml_player *p = maml_create(-1, &Events::cb, &e);
  CHECK_EQ(maml_open(p, clip("dv_p7_fel.mkv").c_str(), nullptr, 0, nullptr), MAML_OK);
  CHECK(e.wait([](const JsonValue &v) { return v.get_string("state", "") == "playing"; }, 5000));
  CHECK_EQ(maml_set_audio_track(p, 3), MAML_OK);
  CHECK(e.wait([](const JsonValue &v) {
          const JsonValue *sel = v.get("selected");
          return v.get_string("type", "") == "tracks" && sel && sel->get_int("audio", -1) == 3;
        }, 5000));
  char *st = maml_get_state_json(p);
  JsonValue sv;
  json_parse(st ? st : "", sv);
  maml_free(st);
  CHECK_EQ(sv.get_int("audio", -1), static_cast<int64_t>(3));
  maml_destroy(p);
}

int main(int argc, char **argv)
{
  if (!exists(clip("dv_p7_fel.mkv"))) {
    fprintf(stderr, "no clips in %s (run test/media/make_media.sh); skipped\n", dir().c_str());
    return 77;
  }
  return check::run_all(argc, argv);
}
