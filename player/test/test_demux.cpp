// SPDX-License-Identifier: GPL-2.0-or-later
//
// Demux tests on the generated Matroska sample: header-only open, tracks,
// the Dolby Vision record, seek on the video index, packet reads, and the
// same over HTTP with a required header and Range requests.
#include <unistd.h>

#include <map>

extern "C" {
#include <libavformat/avformat.h>
}

#include "check.h"
#include "demuxer.h"
#include "http_server.h"
#include "log.h"
#include "sample_mkv.h"

using namespace maml;

static std::string sample_path()
{
  static std::string path = [] {
    std::string p = "/tmp/maml_test_demux_" + std::to_string(getpid()) + ".mkv";
    sample::write(p);
    return p;
  }();
  return path;
}

static void check_sample_header(Demuxer &d)
{
  CHECK_EQ(d.video_index(), 0);
  CHECK(!d.probed());
  CHECK_EQ(d.duration_ms(), sample::kDurationMs);
  CHECK_EQ(d.tracks().size(), static_cast<size_t>(5));
  VideoInfo v = d.video_info();
  CHECK_EQ(v.codec, std::string("hevc"));
  CHECK_EQ(v.profile, std::string("Main 10"));
  CHECK_EQ(v.bit_depth, 10);
  CHECK_EQ(v.width, 3840);
  CHECK_EQ(v.height, 2160);
  CHECK_EQ(v.frame_rate.num, 24000);
  CHECK_EQ(v.frame_rate.den, 1001);
  CHECK(v.dv.present);
  CHECK_EQ(v.dv.profile, 7);
  CHECK_EQ(v.dv.level, 6);
  CHECK(v.dv.rpu_present && v.dv.el_present && v.dv.bl_present);
  CHECK_EQ(v.dv.bl_compat_id, 6);
  CHECK(v.fel);
  CHECK_EQ(v.fel_source, std::string("config"));
  CHECK(v.hdr == HdrType::DolbyVision);
  CHECK_EQ(v.color_trc, std::string("smpte2084"));
  CHECK_EQ(v.color_primaries, std::string("bt2020"));

  const TrackInfo *a = d.track(1);
  CHECK(a && a->type == AVMEDIA_TYPE_AUDIO);
  if (a) {
    CHECK_EQ(a->codec, std::string("ac3"));
    CHECK_EQ(a->language, std::string("eng"));
    CHECK_EQ(a->channels, 6);
    CHECK(a->is_default);
  }
  const TrackInfo *e = d.track(2);
  CHECK(e && e->codec == "eac3" && e->language == "ger" && e->title == "Commentary" && e->commentary);
  const TrackInfo *s = d.track(3);
  CHECK(s && s->type == AVMEDIA_TYPE_SUBTITLE && s->codec == "subrip" && s->hearing_impaired && !s->bitmap);
  const TrackInfo *p = d.track(4);
  CHECK(p && p->codec == "hdmv_pgs_subtitle" && p->bitmap && p->forced && p->language == "fre");
  CHECK_EQ(d.default_audio_index(), 1);
}

// Reads n packets and counts them per stream.
static std::map<int, int> read_some(Demuxer &d, int n, int64_t *first_video_pts = nullptr)
{
  std::map<int, int> count;
  for (int i = 0; i < n; i++) {
    Packet p;
    int r = d.read(p);
    if (r != 0)
      break;
    if (p.stream_index == 0 && first_video_pts && *first_video_pts == kNoPts)
      *first_video_pts = p.pts_us;
    count[p.stream_index]++;
    av_packet_free(&p.pkt);
  }
  return count;
}

TEST(demux_file_header_and_tracks)
{
  log_init();
  Demuxer d;
  Demuxer::Config cfg;
  cfg.url = sample_path();
  CHECK_EQ(d.open(cfg), kOk);
  check_sample_header(d);
}

TEST(demux_select_and_read)
{
  Demuxer d;
  Demuxer::Config cfg;
  cfg.url = "file://" + sample_path();
  CHECK_EQ(d.open(cfg), kOk);
  // Default selection: video and the default audio only.
  std::map<int, int> c = read_some(d, 200);
  CHECK(c[0] > 0);
  CHECK(c[1] > 0);
  CHECK_EQ(c[2], 0);
  CHECK_EQ(c[3], 0);
  d.select(2, 3);
  c = read_some(d, 400);
  CHECK(c[0] > 0);
  CHECK_EQ(c[1], 0);
  CHECK(c[2] > 0);
  CHECK(c[3] > 0);
}

TEST(demux_seek_on_video_index)
{
  Demuxer d;
  Demuxer::Config cfg;
  cfg.url = sample_path();
  CHECK_EQ(d.open(cfg), kOk);
  d.select(-1, -1);  // only video kept, as after a discard of every other stream
  int64_t first = kNoPts;
  CHECK_EQ(d.seek_ms(5500), kOk);
  read_some(d, 5, &first);
  // Key frames are at every 24th frame (1.001 s); 5.5 s lands on 5.005 s.
  CHECK_EQ(first, static_cast<int64_t>(5005000));
  first = kNoPts;
  CHECK_EQ(d.seek_ms(0), kOk);
  read_some(d, 5, &first);
  CHECK_EQ(first, static_cast<int64_t>(0));
  first = kNoPts;
  CHECK_EQ(d.seek_ms(9990), kOk);
  read_some(d, 5, &first);
  CHECK_EQ(first, static_cast<int64_t>(9009000));
  // Read to the end.
  Packet p;
  int r;
  while ((r = d.read(p)) == 0)
    av_packet_free(&p.pkt);
  CHECK_EQ(r, AVERROR_EOF);
}

TEST(demux_missing_file)
{
  Demuxer d;
  Demuxer::Config cfg;
  cfg.url = "/nonexistent/x.mkv";
  CHECK_EQ(d.open(cfg), MAML_ERR_IO);
  CHECK(!d.is_open());
}

TEST(demux_http_with_header)
{
  TestHttpServer server(sample::build(), "X-Emby-Token", "s3cret");
  std::string url = "http://127.0.0.1:" + std::to_string(server.port()) + "/Videos/abc/stream?static=true";

  Demuxer bad;
  Demuxer::Config cfg;
  cfg.url = url;
  cfg.network_timeout_ms = 3000;
  CHECK_EQ(bad.open(cfg), MAML_ERR_IO);
  CHECK(server.unauthorized() >= 1);

  Demuxer d;
  cfg.headers = {{"X-Emby-Token", "s3cret"}};
  CHECK(d.is_network() == false);
  CHECK_EQ(d.open(cfg), kOk);
  CHECK(d.is_network());
  check_sample_header(d);
  int64_t first = kNoPts;
  CHECK_EQ(d.seek_ms(7000), kOk);
  read_some(d, 10, &first);
  CHECK_EQ(first, static_cast<int64_t>(6006000));
  CHECK(server.ranged() >= 1);
}

TEST(demux_abort_unblocks_open)
{
  // A server that accepts and never answers: open must return once aborted.
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof(a));
  socklen_t len = sizeof(a);
  getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len);
  listen(fd, 4);
  Demuxer d;
  Demuxer::Config cfg;
  cfg.url = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/x";
  cfg.network_timeout_ms = 20000;
  std::thread t([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    d.set_abort(true);
  });
  int64_t t0 = mono_us();
  int r = d.open(cfg);
  int64_t took = mono_us() - t0;
  t.join();
  CHECK_EQ(r, MAML_ERR_STATE);
  CHECK(took < 3000000);
  close(fd);
}

TEST(demux_snap_frame_rate)
{
  auto eq = [](AVRational a, int num, int den) { return a.num == num && a.den == den; };
  CHECK(eq(snap_frame_rate({28800, 1201}), 24000, 1001));  // MP4 from ms timestamps
  CHECK(eq(snap_frame_rate({24000, 1001}), 24000, 1001));
  CHECK(eq(snap_frame_rate({24, 1}), 24, 1));
  CHECK(eq(snap_frame_rate({2997, 125}), 24000, 1001));      // 23.976 written short
  CHECK(eq(snap_frame_rate({23976, 1000}), 24000, 1001));
  CHECK(eq(snap_frame_rate({60000, 1001}), 60000, 1001));
  CHECK(eq(snap_frame_rate({12, 1}), 12, 1));                // no standard rate near
  CHECK(eq(snap_frame_rate({0, 1}), 0, 1));
}

TEST(demux_cleanup)
{
  unlink(sample_path().c_str());
}

CHECK_MAIN()
