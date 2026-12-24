// SPDX-License-Identifier: GPL-2.0-or-later
//
// Helpers for the audio and sync tests: clips read with the box's
// libavformat, a PlayerHooks that keeps the output record, the reference
// IEC 61937 stream made the way an earlier test program made it, and the fake
// environment.
#pragma once

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

#include "audio_out.h"
#include "common.h"
#include "hooks.h"

namespace testutil {

using namespace maml;

inline std::string env_or(const char *name, const char *def)
{
  const char *v = getenv(name);
  return v && *v ? v : def;
}

inline std::string media_dir() { return env_or("MAML_TEST_AUDIO_MEDIA", "/out/media/audio"); }
inline std::string out_dir() { return env_or("MAML_TEST_OUT", "/tmp/maml-audio-test"); }

inline bool exists(const std::string &p)
{
  struct stat st;
  return stat(p.c_str(), &st) == 0;
}

inline void mkdirs(const std::string &p)
{
  std::string cur;
  for (size_t i = 0; i <= p.size(); i++) {
    if (i == p.size() || p[i] == '/') {
      if (!cur.empty())
        mkdir(cur.c_str(), 0777);
    }
    if (i < p.size())
      cur += p[i];
  }
}

// Empties dir of earlier sink files (the sink counter is per process, so a
// file from an earlier run can carry a higher number).
inline void clean_dir(const std::string &dir)
{
  DIR *d = opendir(dir.c_str());
  if (!d)
    return;
  while (dirent *e = readdir(d))
    if (strncmp(e->d_name, "alsa-", 5) == 0)
      unlink((dir + "/" + e->d_name).c_str());
  closedir(d);
}

inline std::vector<uint8_t> read_file(const std::string &p)
{
  std::vector<uint8_t> d;
  FILE *f = fopen(p.c_str(), "rb");
  if (!f)
    return d;
  uint8_t buf[65536];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
    d.insert(d.end(), buf, buf + n);
  fclose(f);
  return d;
}

// The newest alsa-<n>-*.raw in dir (highest n).
inline std::string newest_raw(const std::string &dir)
{
  std::string best;
  int best_n = -1;
  DIR *d = opendir(dir.c_str());
  if (!d)
    return best;
  while (dirent *e = readdir(d)) {
    int n;
    if (sscanf(e->d_name, "alsa-%d-", &n) == 1 && n > best_n) {
      best_n = n;
      best = dir + "/" + e->d_name;
    }
  }
  closedir(d);
  return best;
}

// All packets of one audio stream.
struct Clip {
  AVFormatContext *fmt = nullptr;
  int index = -1;
  AVCodecParameters *par = nullptr;  // owned copy (profile may be overridden)
  AVRational tb{1, 1000};
  std::vector<Packet> packets;

  bool open(const std::string &path, int want_index = -1)
  {
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
      return false;
    for (unsigned i = 0; i < fmt->nb_streams; i++)
      if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO && (want_index < 0 || want_index == (int)i)) {
        index = static_cast<int>(i);
        break;
      }
    if (index < 0)
      return false;
    AVStream *st = fmt->streams[index];
    tb = st->time_base;
    par = avcodec_parameters_alloc();
    avcodec_parameters_copy(par, st->codecpar);
    AVPacket *p = av_packet_alloc();
    while (av_read_frame(fmt, p) >= 0) {
      if (p->stream_index == index) {
        Packet k;
        k.pkt = av_packet_clone(p);
        k.stream_index = index;
        k.pts_us = p->pts == AV_NOPTS_VALUE ? kNoPts : av_rescale_q(p->pts, tb, AVRational{1, 1000000});
        k.dts_us = p->dts == AV_NOPTS_VALUE ? kNoPts : av_rescale_q(p->dts, tb, AVRational{1, 1000000});
        k.duration_us = av_rescale_q(p->duration, tb, AVRational{1, 1000000});
        k.keyframe = true;
        packets.push_back(k);
      }
      av_packet_unref(p);
    }
    av_packet_free(&p);
    return !packets.empty();
  }

  ~Clip()
  {
    for (Packet &k : packets)
      av_packet_free(&k.pkt);
    if (par)
      avcodec_parameters_free(&par);
    if (fmt)
      avformat_close_input(&fmt);
  }

  // The first packet whose pts is at or after t_us.
  size_t index_at(int64_t t_us) const
  {
    for (size_t i = 0; i < packets.size(); i++)
      if (packets[i].pts_us != kNoPts && packets[i].pts_us >= t_us)
        return i;
    return packets.size();
  }
};

// The IEC 61937 stream libavformat's spdif muxer (the box's, 63) makes of the
// clip's packets, as an earlier test program fed it (pts and dts unset).
inline std::vector<uint8_t> spdif_reference(const Clip &c, int dtshd_rate)
{
  std::vector<uint8_t> out;
  AVFormatContext *mux = nullptr;
  avformat_alloc_output_context2(&mux, nullptr, "spdif", nullptr);
  AVStream *st = avformat_new_stream(mux, nullptr);
  avcodec_parameters_copy(st->codecpar, c.par);
  st->codecpar->codec_tag = 0;
  st->time_base = c.tb;
  uint8_t *buf = static_cast<uint8_t *>(av_malloc(65536));
  mux->pb = avio_alloc_context(
      buf, 65536, 1, &out, nullptr,
      [](void *o, const uint8_t *b, int n) -> int {
        auto *v = static_cast<std::vector<uint8_t> *>(o);
        v->insert(v->end(), b, b + n);
        return n;
      },
      nullptr);
  AVDictionary *opts = nullptr;
  if (dtshd_rate) {
    av_dict_set_int(&opts, "dtshd_rate", dtshd_rate, 0);
    av_dict_set_int(&opts, "dtshd_fallback_time", -1, 0);
  }
  if (avformat_write_header(mux, &opts) < 0)
    out.clear();
  av_dict_free(&opts);
  AVPacket *p = av_packet_alloc();
  for (const Packet &k : c.packets) {
    av_packet_ref(p, k.pkt);
    p->stream_index = 0;
    p->pts = p->dts = AV_NOPTS_VALUE;
    p->duration = 0;
    av_write_frame(mux, p);
    avio_flush(mux->pb);
    av_packet_unref(p);
  }
  av_packet_free(&p);
  av_freep(&mux->pb->buffer);
  avio_context_free(&mux->pb);
  avformat_free_context(mux);
  return out;
}

// Keeps the output record and errors the module reports.
class Hooks : public PlayerHooks {
 public:
  void update_output(const std::string &k, const std::string &v) override
  {
    std::lock_guard<std::mutex> l(m);
    out[k] = v;
  }
  void update_video_info(const VideoInfo &) override {}
  void on_video_frame(int64_t, int64_t, bool) override {}
  void on_error(int code, const std::string &msg, bool recoverable) override
  {
    std::lock_guard<std::mutex> l(m);
    errors.push_back(msg);
  }
  void emit_event(const std::string &) override {}
  std::string get(const std::string &k)
  {
    std::lock_guard<std::mutex> l(m);
    auto it = out.find(k);
    return it == out.end() ? "" : it->second;
  }
  std::mutex m;
  std::map<std::string, std::string> out;
  std::vector<std::string> errors;
};

inline AudioParams params_for(const Clip &c, const PassthroughCaps &caps)
{
  AudioParams p;
  p.stream_index = c.index;
  p.codecpar = c.par;
  p.time_base = c.tb;
  p.passthrough = caps;
  return p;
}

inline PassthroughCaps no_passthrough()
{
  PassthroughCaps c;
  c.ac3 = c.eac3 = c.truehd = c.dts = c.dtshd = false;
  return c;
}

// Writes packets [from, to) as the core's feeder does: again on kErrAgain.
inline int feed(AudioOut &a, const Clip &c, size_t from, size_t to, std::atomic<bool> *stop = nullptr)
{
  int errors = 0;
  for (size_t i = from; i < to && i < c.packets.size(); i++) {
    for (;;) {
      if (stop && *stop)
        return errors;
      int r = a.write(c.packets[i], 50);
      if (r == kErrAgain)
        continue;
      if (r != kOk)
        errors++;
      break;
    }
  }
  return errors;
}

inline void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

}  // namespace testutil
