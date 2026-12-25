// SPDX-License-Identifier: GPL-2.0-or-later
//
// test_video_hw SYSFS_ROOT RECORD_DIR [filter]
//
// The video and display modules against the fake hardware (MAML_FAKE_HW=1):
// the fake libamcodec, /dev/video10 and DRM card of src/video and
// src/display. Each case plays a title the way the core drives the modules
// (Display open, VideoOut open, feed from a thread, pause(false) after the
// preroll, rect changes, flush, close, Display restore) and then reads the
// record and checks, in order:
//   - the exact codec_init parameters (format, rate 4004 vs 4000, dec_mode,
//     dv_enable, handle),
//   - the CRTC property writes and their order (dv_enable, dv_ll_policy,
//     dv_policy, enable_hdr10plus, dv_debug enable_fel/enable_mel before
//     codec_init; the close sequence),
//   - the sysfs writes (disable_video, nal_skip_policy, tsync, freerun,
//     pre_decode_buf_level, axis, screen_mode),
//   - the modeset (name, FRAC_RATE_POLICY) at the first frame, after
//     codec_init,
//   - the full restore: every CRTC property and sysfs value as found, the
//     menu mode with frac 0.
// against what the box did (recorded with The Martian FEL,
// a P8.1 title, an HDR10 title).
//
// The titles: the clips (MAML_TEST_MEDIA_DIR) demuxed with the
// box's libavformat. The Dolby Vision cases take the HDR10 clip's frames and
// add an EL NAL and a generated RPU (bitwriter.h) to each, with the dvcC
// record of the profile, as a single-track UHD Blu-ray remux carries them.
// Each case's record is copied to RECORD_DIR/<case>.jsonl.
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include "audio_out.h"
#include "av_sync.h"
#include "bitwriter.h"
#include "check.h"
#include "display.h"
#include "drm_layer.h"
#include "hooks.h"
#include "hw.h"
#include "json.h"
#include "video_out.h"

using namespace maml;

namespace {

std::string g_root, g_records, g_log, g_media;

// ------------------------------------------------------------------ world

// Dolby Vision left on by a title closed without a display (seen on the box).
bool g_stale_dv = false;

void reset_world()
{
  std::string cmd = "rm -rf '" + g_root + "'/sys";
  if (system(cmd.c_str()) != 0)
    fprintf(stderr, "rm failed\n");
  hw::fake_seed_defaults();
  fake_kms::reset();
  if (g_stale_dv) {
    fake_kms::set_value(DrmObj::Crtc, "dv_status", 3);
    fake_kms::set_value(DrmObj::Crtc, "dv_video_on", 1);
  }
}

long log_size()
{
  FILE *f = fopen(g_log.c_str(), "rb");
  if (!f)
    return 0;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fclose(f);
  return n;
}

std::vector<JsonValue> read_records(long from, const std::string &save_as)
{
  std::vector<JsonValue> out;
  std::ifstream in(g_log);
  in.seekg(from);
  std::string line, all;
  while (std::getline(in, line)) {
    JsonValue v;
    if (json_parse(line, v) && v.is_object())
      out.push_back(v);
    all += line + "\n";
  }
  std::ofstream(g_records + "/" + save_as + ".jsonl") << all;
  return out;
}

std::string sysfs(const std::string &path)
{
  std::string v;
  hw::read_text(path, &v);
  return v;
}

// ------------------------------------------------------------------ hooks

struct Hooks : PlayerHooks {
  std::mutex m;
  std::map<std::string, std::string> output;
  std::vector<VideoInfo> infos;
  int frames = 0, dropped = 0;
  std::vector<std::string> errors;
  void update_output(const std::string &k, const std::string &v) override
  {
    std::lock_guard<std::mutex> l(m);
    output[k] = v;
  }
  void update_video_info(const VideoInfo &i) override
  {
    std::lock_guard<std::mutex> l(m);
    infos.push_back(i);
  }
  void on_video_frame(int64_t, int64_t, bool d) override
  {
    std::lock_guard<std::mutex> l(m);
    (d ? dropped : frames)++;
  }
  void on_error(int code, const std::string &msg, bool) override
  {
    std::lock_guard<std::mutex> l(m);
    errors.push_back(std::to_string(code) + " " + msg);
  }
  void emit_event(const std::string &) override {}
};

// ------------------------------------------------------------------ titles

enum class Dv { None, P7Fel, P7Mel, P7Placeholder, P81, P84, P5 };

struct Title {
  std::string name;
  std::string clip;          // file in the media directory
  Dv dv = Dv::None;
  AVRational rate{0, 0};     // override of the stream rate (0: keep)
  DvPolicy policy = DvPolicy::Auto;
  int max_packets = 60;
};

Bytes rpu_for(Dv dv)
{
  switch (dv) {
  case Dv::P7Fel: return test::make_rpu_nal(test::rpu_p7_fel());
  case Dv::P7Mel: return test::make_rpu_nal(test::rpu_p7_mel());
  case Dv::P81:
  case Dv::P84: return test::make_rpu_nal(test::rpu_p81());
  case Dv::P5: return test::make_rpu_nal(test::rpu_p5());
  case Dv::P7Placeholder: return Bytes{124, 1, 0x19, 'M', 'A', 'M', 'L', 0x80};
  default: return Bytes();
  }
}

struct Loaded {
  AVFormatContext *fmt = nullptr;
  int vidx = -1;
  std::vector<AVPacket *> pkts;
  VideoInfo info;
  AVRational tb{1, 1000};
  ~Loaded()
  {
    for (AVPacket *p : pkts)
      av_packet_free(&p);
    if (fmt)
      avformat_close_input(&fmt);
  }
};

bool load(const Title &t, Loaded *L)
{
  std::string path = g_media + "/" + t.clip;
  if (avformat_open_input(&L->fmt, path.c_str(), nullptr, nullptr) < 0)
    return false;
  avformat_find_stream_info(L->fmt, nullptr);
  L->vidx = av_find_best_stream(L->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
  if (L->vidx < 0)
    return false;
  AVStream *vs = L->fmt->streams[L->vidx];
  L->tb = vs->time_base;
  AVCodecParameters *cp = vs->codecpar;
  VideoInfo &i = L->info;
  i.stream_index = L->vidx;
  i.codec = avcodec_get_name(cp->codec_id);
  i.width = cp->width;
  i.height = cp->height;
  i.frame_rate = t.rate.num ? t.rate : vs->avg_frame_rate;
  i.bit_depth = cp->format == AV_PIX_FMT_YUV420P10LE ? 10 : 8;
  i.hdr = cp->color_trc == AVCOL_TRC_SMPTE2084 ? HdrType::Hdr10
          : cp->color_trc == AVCOL_TRC_ARIB_STD_B67 ? HdrType::Hlg
                                                   : HdrType::Sdr;
  if (t.dv != Dv::None) {
    i.dv.present = true;
    i.dv.rpu_present = true;
    i.dv.bl_present = true;
    i.dv.level = 6;
    switch (t.dv) {
    case Dv::P7Fel:
    case Dv::P7Mel:
    case Dv::P7Placeholder:
      i.dv.profile = 7;
      i.dv.el_present = true;
      i.dv.bl_compat_id = 6;
      i.fel = true;  // the core's view from the record: EL present
      break;
    case Dv::P81:
      i.dv.profile = 8;
      i.dv.bl_compat_id = 1;
      break;
    case Dv::P84:
      i.dv.profile = 8;
      i.dv.bl_compat_id = 4;
      break;
    case Dv::P5:
      i.dv.profile = 5;
      i.dv.bl_compat_id = 0;
      break;
    default:
      break;
    }
    i.hdr = HdrType::DolbyVision;
  }
  AVPacket *pkt = av_packet_alloc();
  Bytes el = {126, 1, 0x01, 0x02, 0x03};
  Bytes rpu = rpu_for(t.dv);
  while (static_cast<int>(L->pkts.size()) < t.max_packets && av_read_frame(L->fmt, pkt) >= 0) {
    if (pkt->stream_index != L->vidx) {
      av_packet_unref(pkt);
      continue;
    }
    AVPacket *p = av_packet_alloc();
    if (t.dv == Dv::None) {
      av_packet_ref(p, pkt);
    } else {
      // length-prefixed (hvcC, 4 bytes): the frame, then EL (P7) and RPU
      Bytes d(pkt->data, pkt->data + pkt->size);
      auto put = [&](const Bytes &n) {
        for (int k = 3; k >= 0; k--)
          d.push_back(static_cast<uint8_t>(n.size() >> (8 * k)));
        d.insert(d.end(), n.begin(), n.end());
      };
      if (t.dv == Dv::P7Fel || t.dv == Dv::P7Mel || t.dv == Dv::P7Placeholder)
        put(el);
      put(rpu);
      av_new_packet(p, static_cast<int>(d.size()));
      memcpy(p->data, d.data(), d.size());
      av_packet_copy_props(p, pkt);
    }
    L->pkts.push_back(p);
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  return !L->pkts.empty();
}

// ------------------------------------------------------------------ play

struct Script {
  std::vector<std::array<int, 4>> rects;  // set_rect calls after the start
  std::vector<bool> ui;  // set_ui_visible calls: the first before the start, the rest after it
  bool rect_before_open = false;
  std::array<int, 4> first_rect{0, 0, 0, 0};
  bool flush_mid = false;
  int64_t seek_us = 0;  // where flush_mid goes
  bool ui_at_flush = false;  // the controls appear right after flush_mid's flush, as with a skip
  bool hold_feed = false;  // nothing is fed while pause(false) waits for the first picture
  bool standalone = true;
};

struct Result {
  std::vector<JsonValue> rec;
  Hooks hooks;
  VideoStats stats;
  bool drained = false;
  int64_t start_wait_ms = 0;  // how long pause(false) took
  uint64_t shown_while_paused = 0;  // frames released between flush_mid's flush and pause(false)
};

void play(const Title &t, const Script &sc, Result *R)
{
  reset_world();
  Loaded L;
  if (!load(t, &L)) {
    fprintf(stderr, "skip %s: %s/%s not loadable\n", t.name.c_str(), g_media.c_str(), t.clip.c_str());
    return;
  }
  long from = log_size();
  int drm_fd = memfd_create("maml-fake-drm", MFD_CLOEXEC);
  PlayerOptions opts;
  opts.standalone = sc.standalone;
  opts.dv = t.policy;
  std::unique_ptr<AvSync> sync = create_av_sync();
  sync->reset(0);
  sync->set_paused(true);
  std::unique_ptr<Display> display = create_display();
  ModuleContext ctx;
  ctx.drm_fd = drm_fd;
  ctx.shell_owns_drm = !sc.standalone;
  ctx.hooks = &R->hooks;
  ctx.sync = sync.get();
  ctx.display = display.get();
  ctx.options = &opts;
  CHECK_EQ(display->open(ctx), kOk);
  if (sc.rect_before_open)
    display->set_rect(sc.first_rect[0], sc.first_rect[1], sc.first_rect[2], sc.first_rect[3]);

  VideoParams vp;
  vp.stream_index = L.vidx;
  vp.codecpar = L.fmt->streams[L.vidx]->codecpar;
  vp.time_base = L.tb;
  vp.info = L.info;
  vp.dv_policy = t.policy;
  std::unique_ptr<VideoOut> video = create_video_out();
  int r = video->open(vp, ctx);
  CHECK_EQ(r, kOk);
  if (r != kOk) {
    video->close();
    display->restore();
    display->close();
    close(drm_fd);
    R->rec = read_records(from, t.name);
    return;
  }
  if (!sc.ui.empty())
    video->set_ui_visible(sc.ui[0]);
  std::mutex vm;  // the core's per-module lock
  std::atomic<bool> fed{false};
  std::atomic<int> fed_count{0};
  std::atomic<bool> playing{!sc.hold_feed};
  std::thread feeder([&] {
    for (AVPacket *p : L.pkts) {
      Packet pk;
      pk.pkt = p;
      pk.pts_us = p->pts == AV_NOPTS_VALUE ? kNoPts : av_rescale_q(p->pts, L.tb, AVRational{1, 1000000});
      pk.dts_us = p->dts == AV_NOPTS_VALUE ? kNoPts : av_rescale_q(p->dts, L.tb, AVRational{1, 1000000});
      pk.keyframe = p->flags & AV_PKT_FLAG_KEY;
      for (;;) {
        int fr;
        {
          std::lock_guard<std::mutex> l(vm);
          fr = video->feed(pk, 40);
        }
        if (fr == kErrAgain) {
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
          continue;
        }
        break;
      }
      fed_count++;
      while (!playing && fed_count >= 24)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::lock_guard<std::mutex> l(vm);
    video->feed_eos();
    fed = true;
  });
  // preroll: one second of packets (or all of them)
  int64_t t0 = mono_us();
  while (!fed && fed_count < 24 && mono_us() - t0 < 10000000)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  sync->set_paused(false);
  int64_t ts = mono_us();
  {
    std::lock_guard<std::mutex> l(vm);
    video->pause(false);
  }
  R->start_wait_ms = (mono_us() - ts) / 1000;
  playing = true;
  for (const auto &rc : sc.rects) {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    std::lock_guard<std::mutex> l(vm);
    video->set_rect(rc[0], rc[1], rc[2], rc[3]);
  }
  for (size_t i = 1; i < sc.ui.size(); i++) {
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    std::lock_guard<std::mutex> l(vm);
    video->set_ui_visible(sc.ui[i]);
  }
  if (sc.flush_mid) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    feeder.join();
    std::lock_guard<std::mutex> l(vm);
    sync->set_paused(true);
    video->pause(true);
    sync->reset(sc.seek_us);
    uint64_t shown_before = video->stats().frames_released;
    video->flush(sc.seek_us);
    if (sc.ui_at_flush)
      video->set_ui_visible(true);
    // the same packets again from the start
    for (AVPacket *p : L.pkts) {
      Packet pk;
      pk.pkt = p;
      pk.pts_us = av_rescale_q(p->pts, L.tb, AVRational{1, 1000000});
      pk.keyframe = p->flags & AV_PKT_FLAG_KEY;
      while (video->feed(pk, 40) == kErrAgain) {
      }
    }
    video->feed_eos();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    R->shown_while_paused = video->stats().frames_released - shown_before;
    sync->set_paused(false);
    video->pause(false);
  }
  int64_t td = mono_us();
  while (!video->drained() && mono_us() - td < 30000000)
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  R->drained = video->drained();
  if (feeder.joinable())
    feeder.join();
  R->stats = video->stats();
  {
    std::lock_guard<std::mutex> l(vm);
    sync->set_paused(true);
    video->pause(true);
    video->close();
  }
  video.reset();
  display->restore();
  display->close();
  close(drm_fd);
  R->rec = read_records(from, t.name);
}

// ------------------------------------------------------------------ record queries

std::string str(const JsonValue &v, const char *k) { return v.get_string(k, ""); }

// MAML_TEST_DUMP=1 prints each case's event list.
bool failures_dump() { return getenv("MAML_TEST_DUMP") != nullptr; }

// One line per record, for order checks: "drm set dv_enable=1",
// "sysfs /sys/class/tsync/enable=0", "amcodec codec_init", "drm modeset 2160p24hz frac 1".
std::vector<std::string> events(const std::vector<JsonValue> &rec)
{
  std::vector<std::string> e;
  for (const JsonValue &v : rec) {
    std::string c = str(v, "component"), op = str(v, "op");
    if (c == "drm" && op == "set")
      e.push_back("drm " + str(v, "name") + "=" + std::to_string(v.get_int("value", -1)));
    else if (c == "drm" && op == "set_string")
      e.push_back("drm " + str(v, "name") + "=" + str(v, "value"));
    else if (c == "drm" && op == "modeset")
      e.push_back("modeset " + str(v, "mode") + " frac " + std::to_string(v.get_int("frac", -1)));
    else if (c == "drm")
      e.push_back("drm " + op);
    else if (c == "sysfs" && op == "write")
      e.push_back(str(v, "path") + "=" + str(v, "value"));
    else if (c == "amcodec" && op != "write" && op != "checkin_pts")
      e.push_back("amcodec " + op);
    else if (c == "v4l" && (op == "open" || op == "close"))
      e.push_back("v4l " + op);
  }
  return e;
}

// Index of the first event equal to s at or after from; -1 when none.
int find(const std::vector<std::string> &e, const std::string &s, int from = 0)
{
  for (size_t i = from < 0 ? 0 : static_cast<size_t>(from); i < e.size(); i++)
    if (e[i] == s)
      return static_cast<int>(i);
  return -1;
}

int count(const std::vector<std::string> &e, const std::string &s)
{
  int n = 0;
  for (const std::string &x : e)
    n += x == s;
  return n;
}

// The events must appear in this order (others may come between).
bool in_order(const std::vector<std::string> &e, const std::vector<std::string> &want, std::string *missing)
{
  int at = 0;
  for (const std::string &w : want) {
    int i = find(e, w, at);
    if (i < 0) {
      *missing = w;
      return false;
    }
    at = i + 1;
  }
  return true;
}

#define CHECK_ORDER(ev, ...)                                         \
  do {                                                               \
    std::string miss_;                                               \
    bool ok_ = in_order(ev, {__VA_ARGS__}, &miss_);                  \
    if (!ok_)                                                        \
      check::fail(__FILE__, __LINE__, "not in order, from: " + miss_); \
  } while (0)

const JsonValue *codec_init(const std::vector<JsonValue> &rec)
{
  for (const JsonValue &v : rec)
    if (str(v, "component") == "amcodec" && str(v, "op") == "codec_init")
      return &v;
  return nullptr;
}

void dump(const std::vector<std::string> &e)
{
  for (const std::string &s : e)
    fprintf(stderr, "    %s\n", s.c_str());
}

// What every path ends with: the idle box of measurements on the box.
void check_restored(const std::vector<std::string> &e)
{
  CHECK_EQ(sysfs("/sys/class/display/mode"), std::string("2160p60hz"));
  CHECK_EQ(fake_kms::value(DrmObj::Connector, "FRAC_RATE_POLICY"), 0ull);
  CHECK_EQ(sysfs("/sys/class/tsync/enable"), std::string("1"));
  CHECK_EQ(sysfs("/sys/class/video/freerun_mode"), std::string("1"));
  CHECK_EQ(sysfs("/sys/class/video/disable_video"), std::string("1"));
  CHECK_EQ(sysfs("/sys/class/video/axis"), std::string("0 278 3839 1881"));
  CHECK_EQ(sysfs("/sys/class/video/screen_mode"), std::string("1"));
  CHECK_EQ(sysfs("/sys/module/amvdec_h265/parameters/nal_skip_policy"), std::string("2"));
  CHECK_EQ(sysfs("/sys/module/aml_media/parameters/amdv_graphic_max"), std::string("0"));
  CHECK_EQ(sysfs("/sys/class/amdolby_vision/force_priority"), std::string("0"));
  CHECK_EQ(sysfs("/sys/module/amvdec_h265/parameters/pre_decode_buf_level"), std::string("4096"));
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "dv_enable"), 0ull);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "dv_ll_policy"), 0ull);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "dv_policy"), 1ull);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "dv_mode"), 5ull);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "enable_hdr10plus"), 1ull);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "hdr_policy"), 1ull);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "force_output"), 0ull);
  // the close order of Kodi's CloseDecoder, then the menu mode
  CHECK_ORDER(e, "amcodec codec_close", "/sys/class/tsync/enable=1", "drm dv_debug=enable_fel 0",
              "drm dv_debug=enable_mel 0", "drm dv_debug=force_unmap", "/sys/class/video/disable_video=1",
              "v4l close", "modeset 2160p60hz frac 0");
  // the primary plane came back (standalone)
  int off = find(e, "drm primary_off");
  if (off >= 0)
    CHECK(find(e, "drm primary_restore", off) > off);
}

void check_common_open(const std::vector<std::string> &e)
{
  // Kodi OpenDecoder order: /dev/video10, disable_video 1, ..., codec_init,
  // pause, control calls, tsync 0, (header), freerun 1; the mode at the
  // first frame; disable_video 0 after it.
  CHECK_ORDER(e, "v4l open", "/sys/class/video/disable_video=1", "amcodec codec_init", "amcodec codec_pause",
              "amcodec codec_set_cntl_mode", "amcodec codec_set_video_delay_limited_ms",
              "amcodec codec_set_cntl_avthresh", "amcodec codec_set_cntl_syncthresh", "/sys/class/tsync/enable=0",
              "/sys/class/video/freerun_mode=1");
}

}  // namespace

// ------------------------------------------------------------------ cases

TEST(p7_fel)
{
  Title t{"p7_fel", "hevc_main10_hdr10.mkv", Dv::P7Fel};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci);
  if (ci) {
    CHECK_EQ(str(*ci, "video_type"), std::string("HEVC"));
    CHECK_EQ(ci->get_int("format", -1), 15ll);
    CHECK_EQ(ci->get_int("rate", -1), 4004ll);  // 23.976
    CHECK_EQ(str(*ci, "dec_mode"), std::string("STREAM"));
    CHECK_EQ(ci->get_int("dv_enable", -1), 1ll);
    CHECK_EQ(ci->get_int("video_path", -1), 1ll);
    CHECK_EQ(ci->get_int("param", -1), 1ll);
    CHECK_EQ(ci->get_int("width", -1), 1920ll);
    CHECK_EQ(str(*ci, "handle"), std::string("/dev/amstream_dves_hevc"));
    CHECK_EQ(ci->get_int("ratio", -1), static_cast<long long>((1u << 16) | 1u));
  }
  check_common_open(e);
  // FEL open: DV properties, enable_fel then enable_mel, nal_skip 1,
  // all before codec_init; the mode at the first frame after it
  CHECK_ORDER(e, "/sys/class/video/disable_video=1", "drm dv_enable=1", "drm dv_ll_policy=0", "drm dv_policy=1",
              "drm enable_hdr10plus=0", "drm dv_debug=enable_fel 1", "drm dv_debug=enable_mel 1",
              "/sys/module/amvdec_h264/parameters/dec_control=4",
              "/sys/module/amvdec_h265/parameters/nal_skip_policy=1", "amcodec codec_init",
              "/sys/class/tsync/enable=0", "/sys/class/video/freerun_mode=1", "modeset 2160p24hz frac 1",
              "/sys/class/video/axis=0 0 3839 2159", "/sys/class/video/screen_mode=1", "drm primary_off",
              "/sys/class/video/disable_video=0");
  // stream mode: pre_decode_buf_level size/10 before the gate, 4096 after
  CHECK(find(e, "/sys/module/amvdec_h265/parameters/pre_decode_buf_level=1572864") >= 0);
  CHECK(find(e, "/sys/module/amvdec_h265/parameters/pre_decode_buf_level=4096") >
        find(e, "/sys/module/amvdec_h265/parameters/pre_decode_buf_level=1572864"));
  // close: wait for DV to go, then enable_hdr10plus 1, dv_enable 0
  CHECK_ORDER(e, "amcodec codec_close", "/sys/class/tsync/enable=1", "drm enable_hdr10plus=1", "drm dv_enable=0",
              "drm dv_debug=enable_fel 0");
  CHECK_EQ(count(e, "modeset 2160p24hz frac 1"), 1);
  check_restored(e);
  // the RPU decided: FEL, from the RPU
  bool rpu_info = false;
  for (const VideoInfo &i : R.hooks.infos)
    rpu_info = rpu_info || (i.fel && i.fel_source == "rpu");
  CHECK(rpu_info);
  CHECK_EQ(R.hooks.output["dolby_vision"], std::string("\"FEL\""));
  CHECK(R.drained);
  CHECK(R.stats.frames_released + R.stats.frames_dropped == R.stats.frames_decoded);
  CHECK(R.stats.frames_decoded == 60);
  // the HDMI settle (300 ms here) came before the first frame was released
  // for display
  int64_t t_mode = -1, t_release = -1;
  for (const JsonValue &v : R.rec) {
    if (t_mode < 0 && str(v, "op") == "modeset")
      t_mode = v.get_int("t_us", 0);
    if (t_release < 0 && str(v, "op") == "qbuf" && !v.get_bool("drop", true))
      t_release = v.get_int("t_us", 0);
  }
  CHECK(t_mode > 0 && t_release > t_mode + 300000);
  if (failures_dump())
    dump(e);
}

TEST(p7_mel)
{
  Title t{"p7_mel", "hevc_main10_hdr10.mkv", Dv::P7Mel};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci);
  if (ci) {
    CHECK_EQ(str(*ci, "dec_mode"), std::string("FRAME"));
    CHECK_EQ(ci->get_int("dv_enable", -1), 1ll);
    CHECK_EQ(str(*ci, "handle"), std::string("/dev/amstream_dves_hevc_frame"));
  }
  check_common_open(e);
  // MEL: DV on, frame mode, no dv_debug at open, nal_skip 2
  CHECK_ORDER(e, "drm dv_enable=1", "drm dv_ll_policy=0", "drm dv_policy=1", "drm enable_hdr10plus=0",
              "/sys/module/amvdec_h265/parameters/nal_skip_policy=2", "amcodec codec_init", "modeset 2160p24hz frac 1");
  CHECK_EQ(count(e, "drm dv_debug=enable_fel 1"), 0);
  CHECK_EQ(count(e, "drm dv_debug=enable_mel 1"), 0);
  CHECK(find(e, "/sys/module/amvdec_h265/parameters/pre_decode_buf_level=1572864") < 0);
  check_restored(e);
  CHECK_EQ(R.hooks.output["dolby_vision"], std::string("\"MEL\""));
  CHECK(R.drained);
  if (failures_dump())
    dump(e);
}

TEST(p7_placeholder_rpu_falls_back_to_record)
{
  // make_dv_clip's RPU does not parse: the configuration record decides
  // (EL present -> FEL).
  Title t{"p7_placeholder", "hevc_main10_hdr10.mkv", Dv::P7Placeholder};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci && str(*ci, "dec_mode") == "STREAM");
  CHECK(R.drained);
}

TEST(p7_policy_off_and_mel_forced)
{
  Title t{"p7_dv_off", "hevc_main10_hdr10.mkv", Dv::P7Fel};
  t.policy = DvPolicy::Off;
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci && ci->get_int("dv_enable", -1) == 0 && str(*ci, "dec_mode") == "FRAME");
  CHECK(find(e, "drm dv_enable=0") >= 0 && find(e, "drm dv_enable=1") < 0);
  // the base layer's signal: HDR10 (compatibility id 6)
  bool hdr10 = false;
  for (const VideoInfo &i : R.hooks.infos)
    hdr10 = hdr10 || i.hdr == HdrType::Hdr10;
  CHECK(hdr10);
  CHECK_EQ(sysfs("/sys/class/amhdmitx/amhdmitx0/hdmi_hdr_status"), std::string("SDR"));
  check_restored(e);

  Title m{"p7_policy_mel", "hevc_main10_hdr10.mkv", Dv::P7Fel};
  m.policy = DvPolicy::Mel;
  Result M;
  play(m, Script(), &M);
  const JsonValue *mi = codec_init(M.rec);
  CHECK(mi && str(*mi, "dec_mode") == "FRAME" && mi->get_int("dv_enable", -1) == 1);
}

TEST(p81_at_24)
{
  // P8.1 at 24.000: frame mode, no dv_debug, rate 4000,
  // 2160p24hz with FRAC_RATE_POLICY 0
  Title t{"p81_24", "hevc_main10_hdr10.mkv", Dv::P81, AVRational{24, 1}};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci);
  if (ci) {
    CHECK_EQ(ci->get_int("rate", -1), 4000ll);
    CHECK_EQ(str(*ci, "dec_mode"), std::string("FRAME"));
    CHECK_EQ(ci->get_int("dv_enable", -1), 1ll);
  }
  CHECK_ORDER(e, "drm dv_enable=1", "/sys/module/amvdec_h265/parameters/nal_skip_policy=2", "amcodec codec_init",
              "modeset 2160p24hz frac 0", "/sys/class/video/disable_video=0");
  CHECK_EQ(count(e, "drm dv_debug=enable_fel 1"), 0);
  CHECK_EQ(R.hooks.output["dolby_vision"], std::string("\"single layer\""));
  check_restored(e);
  if (failures_dump())
    dump(e);
}

TEST(p84_and_p5)
{
  Title t{"p84", "hevc_main10_hdr10.mkv", Dv::P84};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci && ci->get_int("dv_enable", -1) == 1 && str(*ci, "dec_mode") == "FRAME");
  check_restored(events(R.rec));
  Title p5{"p5", "hevc_main10_hdr10.mkv", Dv::P5};
  Result Q;
  play(p5, Script(), &Q);
  const JsonValue *qi = codec_init(Q.rec);
  CHECK(qi && qi->get_int("dv_enable", -1) == 1 && str(*qi, "dec_mode") == "FRAME");
  check_restored(events(Q.rec));
}

TEST(hdr10_23976)
{
  // HDR10: dv_enable 0, frame mode, rate 4004, 2160p24hz
  // frac 1; close still writes the three dv_debug strings
  Title t{"hdr10_23976", "hevc_main10_hdr10.mkv", Dv::None};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci);
  if (ci) {
    CHECK_EQ(ci->get_int("rate", -1), 4004ll);
    CHECK_EQ(str(*ci, "dec_mode"), std::string("FRAME"));
    CHECK_EQ(ci->get_int("dv_enable", -1), 0ll);
  }
  check_common_open(e);
  CHECK_ORDER(e, "drm dv_enable=0", "/sys/module/amvdec_h265/parameters/nal_skip_policy=2", "amcodec codec_init",
              "modeset 2160p24hz frac 1", "/sys/class/video/disable_video=0");
  CHECK_EQ(count(e, "drm enable_hdr10plus=0"), 0);
  CHECK_EQ(count(e, "drm enable_hdr10plus=1"), 0);  // the sink has no HDR10+ (hdr_cap 58)
  check_restored(e);
  if (failures_dump())
    dump(e);
}

TEST(hdr10_after_stale_dv)
{
  Title t{"hdr10_stale_dv", "hevc_main10_hdr10.mkv", Dv::None};
  Result R;
  g_stale_dv = true;
  play(t, Script(), &R);
  g_stale_dv = false;
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  CHECK_ORDER(e, "drm dv_enable=1", "drm dv_enable=0", "amcodec codec_init");
  check_restored(e);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "dv_status"), 0ull);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "dv_video_on"), 0ull);
  CHECK_EQ(fake_kms::value(DrmObj::Crtc, "dv_enable"), 0ull);
}

TEST(sdr_avc_24)
{
  // H.264 SDR 24.000 at 1280x720: 2160p24hz frac 0 (the output stays 2160p)
  Title t{"sdr_avc_24", "avc_high_sdr.mkv", Dv::None};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci);
  if (ci) {
    CHECK_EQ(str(*ci, "video_type"), std::string("H264"));
    CHECK_EQ(ci->get_int("format", -1), 4ll);
    CHECK_EQ(ci->get_int("rate", -1), 4000ll);
    CHECK_EQ(str(*ci, "dec_mode"), std::string("FRAME"));
  }
  CHECK_ORDER(e, "drm dv_enable=0", "/sys/module/amvdec_h264/parameters/dec_control=4", "amcodec codec_init",
              "modeset 2160p24hz frac 0", "/sys/class/video/axis=0 0 3839 2159");
  // H.264 does not touch the HEVC module parameters
  CHECK(find(e, "/sys/module/amvdec_h265/parameters/nal_skip_policy=2") < 0);
  check_restored(e);
  CHECK(R.drained);
}

TEST(hevc_1080p_23976_vs_24)
{
  // A 1080p HEVC title at 23.976 and the same at 24: 2160p24hz, frac 1 vs 0
  Title a{"hevc1080_23976", "hevc_main10_hdr10.mkv", Dv::None, AVRational{24000, 1001}, DvPolicy::Auto, 30};
  Title b{"hevc1080_24", "hevc_main10_hdr10.mkv", Dv::None, AVRational{24, 1}, DvPolicy::Auto, 30};
  Result A, B;
  play(a, Script(), &A);
  play(b, Script(), &B);
  if (A.rec.empty() || B.rec.empty())
    return;
  auto ea = events(A.rec), eb = events(B.rec);
  CHECK(find(ea, "modeset 2160p24hz frac 1") >= 0);
  CHECK(find(eb, "modeset 2160p24hz frac 0") >= 0);
  CHECK(codec_init(A.rec)->get_int("rate", -1) == 4004);
  CHECK(codec_init(B.rec)->get_int("rate", -1) == 4000);
  CHECK(fake_kms::value(DrmObj::Connector, "FRAC_RATE_POLICY") == 0);  // after restore
}

TEST(av1_hdr10)
{
  Title t{"av1_hdr10", "av1_10bit_hdr10.mkv", Dv::None};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  const JsonValue *ci = codec_init(R.rec);
  CHECK(ci && str(*ci, "video_type") == "AV1" && ci->get_int("format", -1) == 18);
  CHECK(find(e, "/sys/module/amvdec_av1_fb/parameters/front_back_mode=0") >= 0);
  CHECK_EQ(sysfs("/sys/module/amvdec_av1_fb/parameters/front_back_mode"), std::string("1"));  // restored
  check_restored(e);
}

TEST(rect_transitions)
{
  // A UI window before open, full screen, a window again, full screen:
  // axis keeps the 2.39:1-ish aspect of the clip? The clip is 16:9, so the
  // window is the rectangle itself; the rect is scaled from the menu
  // mode's 3840x2160 into the 2160p24 output (same size).
  Title t{"rect", "hevc_main10_hdr10.mkv", Dv::None};
  Script sc;
  sc.rect_before_open = true;
  sc.first_rect = {2400, 200, 1280, 720};
  sc.rects = {{0, 0, 0, 0}, {100, 1300, 960, 540}, {0, 0, 0, 0}};
  Result R;
  play(t, sc, &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  CHECK_ORDER(e, "/sys/class/video/axis=2400 200 3679 919", "/sys/class/video/axis=0 0 3839 2159",
              "/sys/class/video/axis=100 1300 1059 1839", "/sys/class/video/axis=0 0 3839 2159");
  CHECK_EQ(R.hooks.output["rect"], std::string("null"));
  check_restored(e);
}

TEST(shell_keeps_primary_plane)
{
  Title t{"under_shell", "hevc_main10_hdr10.mkv", Dv::None, AVRational{0, 0}, DvPolicy::Auto, 20};
  Script sc;
  sc.standalone = false;
  Result R;
  play(t, sc, &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  CHECK_EQ(count(e, "drm primary_off"), 0);
  check_restored(e);
}

TEST(flush_is_kodi_reset)
{
  Title t{"flush", "hevc_main10_hdr10.mkv", Dv::P7Fel};
  Script sc;
  sc.flush_mid = true;
  Result R;
  play(t, sc, &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  CHECK_ORDER(e, "amcodec codec_init", "/sys/class/video/blackout_policy=0", "amcodec codec_pause",
              "amcodec codec_reset", "amcodec codec_set_video_delay_limited_ms", "/sys/class/video/blackout_policy=1");
  // The buffer gate does not close again: the decoder starts on the first
  // data of the new position, not at 10 % of its buffer.
  const std::string pre = "/sys/module/amvdec_h265/parameters/pre_decode_buf_level=";
  int reset_at = find(e, "amcodec codec_reset");
  CHECK(find(e, pre + "4096", reset_at) > reset_at);
  for (size_t i = reset_at < 0 ? 0 : static_cast<size_t>(reset_at); i < e.size(); i++)
    CHECK(e[i].rfind(pre, 0) != 0 || e[i] == pre + "4096");
  // the mode is not set again after the reset
  CHECK_EQ(count(e, "modeset 2160p24hz frac 1"), 1);
  // the header went in again after the reset (a write before the first checkin)
  bool header_again = false;
  bool after_reset = false;
  for (const JsonValue &v : R.rec) {
    if (str(v, "op") == "codec_reset")
      after_reset = true;
    else if (after_reset && str(v, "op") == "checkin_pts")
      break;
    else if (after_reset && str(v, "op") == "write")
      header_again = true;
  }
  CHECK(header_again);
  // QBUF never out of order, never an unknown index
  for (const JsonValue &v : R.rec)
    if (str(v, "component") == "v4l" && str(v, "op") == "qbuf")
      CHECK(!v.get("error"));
  check_restored(e);
  CHECK(R.drained);
}

// The decoder reset takes the picture off a Dolby Vision screen, so a seek
// while paused must show the picture at the new position, and only that one.
TEST(seek_while_paused_shows_one_picture)
{
  for (Dv dv : {Dv::P7Fel, Dv::None}) {
    Title t{"paused_seek", "hevc_main10_hdr10.mkv", dv};
    Script sc;
    sc.flush_mid = true;
    sc.seek_us = 300000;
    Result R;
    play(t, sc, &R);
    if (R.rec.empty())
      return;
    CHECK_EQ(R.shown_while_paused, static_cast<uint64_t>(1));
    // On the screen go the decoder's first picture after the reset, at once,
    // and then the one at the target; everything between is dropped.
    bool after_reset = false;
    int64_t first = -1;
    int64_t cover = -1;
    int64_t dropped = 0;
    for (const JsonValue &v : R.rec) {
      if (str(v, "op") == "codec_reset")
        after_reset = true;
      else if (after_reset && str(v, "op") == "qbuf") {
        if (v.get_bool("drop", false)) {
          dropped++;
        } else if (cover < 0) {
          cover = v.get_int("pts_us", -1);
          CHECK_EQ(dropped, 0);
        } else {
          first = v.get_int("pts_us", -1);
          break;
        }
      }
    }
    CHECK(cover >= 0 && cover < 300000 - 42000);
    CHECK(dropped > 0);
    CHECK(first >= 300000 - 42000 && first <= 300000 + 42000);
    CHECK(R.drained);
  }
}

// Graphics priority costs the film some brightness, so it is on exactly while
// the controls are on screen, only with a Dolby Vision picture, and never left on.
TEST(graphics_priority_follows_the_controls)
{
  const std::string on = "/sys/class/amdolby_vision/force_priority=1";
  const std::string off = "/sys/class/amdolby_vision/force_priority=0";
  const std::string max_on = "/sys/module/aml_media/parameters/amdv_graphic_max=400";
  const std::string max_off = "/sys/module/aml_media/parameters/amdv_graphic_max=0";
  for (Dv dv : {Dv::P7Fel, Dv::None}) {
    Title t{"ui_visible", "hevc_main10_hdr10.mkv", dv};
    Script sc;
    sc.ui = {true, false, false, true, true};  // still up at the close
    Result R;
    play(t, sc, &R);
    if (R.rec.empty())
      return;
    auto e = events(R.rec);
    bool is_dv = dv != Dv::None;
    CHECK_EQ(count(e, on), is_dv ? 2 : 0);
    CHECK_EQ(count(e, off), is_dv ? 2 : 0);
    if (is_dv)
      CHECK_ORDER(e, "/sys/class/video/disable_video=0", on, max_on, off, max_off, on, max_on, off, max_off,
                  "amcodec codec_close");
    check_restored(e);
  }
  // nobody says the controls are up: never on
  Title t{"ui_never", "hevc_main10_hdr10.mkv", Dv::P7Fel};
  Result R;
  play(t, Script(), &R);
  CHECK_EQ(count(events(R.rec), on), 0);
}

// A skip shows the controls. The write for them between the decoder reset and
// the new picture sends the HDMI output to SDR and back (the TV goes black).
TEST(controls_wait_for_the_new_picture_after_a_flush)
{
  Title t{"ui_at_flush", "hevc_main10_hdr10.mkv", Dv::P7Fel};
  Script sc;
  sc.flush_mid = true;
  sc.ui_at_flush = true;
  Result R;
  play(t, sc, &R);
  if (R.rec.empty())
    return;
  auto e = events(R.rec);
  CHECK_ORDER(e, "amcodec codec_init", "amcodec codec_reset", "/sys/class/amdolby_vision/force_priority=1", "amcodec codec_close");
  CHECK_EQ(count(e, "/sys/class/amdolby_vision/force_priority=1"), 1);
  bool after_reset = false;
  int64_t picture = -1;
  int64_t write = -1;
  for (const JsonValue &v : R.rec) {
    if (str(v, "op") == "codec_reset")
      after_reset = true;
    else if (after_reset && picture < 0 && str(v, "op") == "qbuf" && !v.get_bool("drop", true))
      picture = v.get_int("t_us", -1);
    else if (after_reset && write < 0 && str(v, "path").find("force_priority") != std::string::npos)
      write = v.get_int("t_us", -1);
  }
  CHECK(picture > 0);
  CHECK(write >= picture + 140000);
  check_restored(e);
}

TEST(a_nearly_empty_buffer_does_not_hold_up_the_start)
{
  // A quiet opening: what has been fed is less than the 10 % at which
  // pictures are fetched, and nothing more comes for now.
  Title t{"quiet_opening", "hevc_main10_hdr10.mkv", Dv::P7Fel};
  Script sc;
  sc.hold_feed = true;
  Result R;
  play(t, sc, &R);
  if (R.rec.empty())
    return;
  int64_t opened = -1;
  int64_t picture = -1;
  for (const JsonValue &v : R.rec) {
    if (opened < 0 && str(v, "op") == "codec_init")
      opened = v.get_int("t_us", -1);
    else if (picture < 0 && str(v, "op") == "dqbuf")
      picture = v.get_int("t_us", -1);
  }
  CHECK(opened >= 0 && picture > opened);
  CHECK(picture - opened < 1000000);
  check_restored(events(R.rec));
}

// Trailers before a film: the mode stays from one title to the next, and
// goes back once at the end. After HDR it goes back at once.
TEST(mode_kept_for_the_next_title)
{
  reset_world();
  long from = log_size();
  int drm_fd = memfd_create("maml-fake-drm", MFD_CLOEXEC);
  PlayerOptions opts;
  Hooks hooks;
  std::unique_ptr<AvSync> sync = create_av_sync();
  ModuleContext ctx;
  ctx.drm_fd = drm_fd;
  ctx.shell_owns_drm = true;
  ctx.hooks = &hooks;
  ctx.sync = sync.get();
  ctx.options = &opts;
  VideoInfo film;
  film.width = 1920;
  film.height = 1080;
  film.frame_rate = AVRational{24000, 1001};
  std::unique_ptr<Display> display = create_display();
  CHECK_EQ(display->open(ctx), kOk);
  CHECK(!display->keep_mode());  // nothing was changed yet
  CHECK_EQ(display->set_mode_for_video(film), kOk);
  CHECK(display->keep_mode());
  display->reuse(ctx);
  CHECK_EQ(display->set_mode_for_video(film), kOk);
  std::vector<std::string> e = events(read_records(from, "kept_1"));
  CHECK_EQ(count(e, "modeset 2160p24hz frac 1"), 1);
  CHECK_EQ(count(e, "modeset 2160p60hz frac 0"), 0);
  // 24 instead of 23.976, and a rate that is only an average, stay in it too.
  film.frame_rate = AVRational{24, 1};
  CHECK_EQ(display->set_mode_for_video(film), kOk);
  film.frame_rate = AVRational{63540000, 2538317};
  film.uneven_rate = true;
  CHECK_EQ(display->set_mode_for_video(film), kOk);
  e = events(read_records(from, "kept_uneven"));
  CHECK_EQ(static_cast<int>(std::count_if(e.begin(), e.end(), [](const std::string &x) { return x.rfind("modeset ", 0) == 0; })), 1);
  film.frame_rate = AVRational{50, 1};  // too far off: a mode of its own
  CHECK_EQ(display->set_mode_for_video(film), kOk);
  CHECK_EQ(count(events(read_records(from, "kept_far")), "modeset 2160p50hz frac 0"), 1);
  film.frame_rate = AVRational{24000, 1001};
  film.uneven_rate = false;
  CHECK(display->keep_mode());
  display->reuse(ctx);
  film.hdr = HdrType::Hdr10;
  CHECK_EQ(display->set_mode_for_video(film), kOk);
  CHECK(!display->keep_mode());
  display->restore();
  display->close();
  close(drm_fd);
  e = events(read_records(from, "kept_2"));
  CHECK_EQ(count(e, "modeset 2160p24hz frac 1"), 2);  // again for the HDR signalling
  CHECK_EQ(count(e, "modeset 2160p60hz frac 0"), 1);
}

TEST(qbuf_in_dequeue_order)
{
  Title t{"qbuf", "hevc_main10_hdr10.mkv", Dv::None};
  Result R;
  play(t, Script(), &R);
  if (R.rec.empty())
    return;
  std::vector<int64_t> dq, q;
  for (const JsonValue &v : R.rec) {
    if (str(v, "component") != "v4l")
      continue;
    if (str(v, "op") == "dqbuf")
      dq.push_back(v.get_int("index", -1));
    if (str(v, "op") == "qbuf") {
      q.push_back(v.get_int("index", -1));
      CHECK(!v.get("error"));
    }
  }
  CHECK(!dq.empty());
  CHECK(dq == q);
  CHECK(dq.front() >= 331672);
  // presentation order out of the decoder (pts increasing)
  int64_t last = -1;
  bool ordered = true;
  for (const JsonValue &v : R.rec)
    if (str(v, "component") == "v4l" && str(v, "op") == "dqbuf") {
      ordered = ordered && v.get_int("pts_us", 0) > last;
      last = v.get_int("pts_us", 0);
    }
  CHECK(ordered);
}

int main(int argc, char **argv)
{
  if (argc < 3) {
    fprintf(stderr, "usage: test_video_hw SYSFS_ROOT RECORD_DIR [filter]\n");
    return 2;
  }
  g_root = argv[1];
  g_records = argv[2];
  const char *m = getenv("MAML_TEST_MEDIA_DIR");
  g_media = m && *m ? m : "/out/media/video";
  std::string cmd = "rm -rf '" + g_root + "' '" + g_records + "' && mkdir -p '" + g_records + "'";
  if (system(cmd.c_str()) != 0)
    return 2;
  g_log = g_records + "/all.jsonl";
  setenv("MAML_SYSFS_ROOT", g_root.c_str(), 1);
  setenv("MAML_FAKE_HW_LOG", g_log.c_str(), 1);
  if (!hw::fake()) {
    fprintf(stderr, "MAML_FAKE_HW=1 is required\n");
    return 2;
  }
  FILE *probe = fopen((g_media + "/hevc_main10_hdr10.mkv").c_str(), "rb");
  if (!probe) {
    fprintf(stderr, "media not found in %s\n", g_media.c_str());
    return 77;
  }
  fclose(probe);
  return check::run_all(argc - 2, argv + 2);
}
