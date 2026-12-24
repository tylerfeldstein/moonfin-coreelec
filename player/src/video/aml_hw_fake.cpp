// SPDX-License-Identifier: GPL-2.0-or-later
//
// The fake decoder (MAML_FAKE_HW=1): AmCodec and FrameQueue over one
// simulated Amlogic decoder. See aml_hw.h. What it models, from measurements on the box:
//   - codec_init records every parameter; the handle names are the ones
//     saw (/dev/amstream_dves_hevc in stream mode, _frame in frame mode,
//     cntl /dev/amvideo).
//   - A byte buffer of fake_vbuf_size() bytes: codec_write accepts what
//     fits and fails with EAGAIN when full; codec_get_vbuf_state reports
//     it. In stream mode decoding starts only once the buffer holds
//     pre_decode_buf_level bytes (read from the fake sysfs, as the driver
//     reads its module parameter).
//   - Each codec_checkin_pts_us64 starts a frame; the bytes written after
//     it belong to it. In stream mode a frame is complete when the next one
//     starts or after 20 ms without writes (the decoder needs the next
//     start code); in frame mode at once.
//   - Decoded frames leave in pts order after a reorder delay of 6 frames (x265 streams reorder up to 5),
//     through a pool of 16 buffers shared with the frames the player holds,
//     with buffer indexes from 331672 up ("index 337445").
//   - VIDIOC_QBUF must come in dequeue order (a violation is recorded).
//   - The first frame out tells the fake card (src/display) that video
//     started, so dv_status/dv_video_on and the HDMI status follow;
//     codec_close tells it the video stopped.
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <set>
#include <vector>

#include "../display/drm_layer.h"
#include "aml_hw.h"
#include "common.h"
#include "hw.h"
#include "json.h"
#include "log.h"

namespace maml {

int fake_vbuf_size()
{
  static const int v = [] {
    const char *e = getenv("MAML_FAKE_VBUF_SIZE");
    int n = e && *e ? atoi(e) : 15728640;
    return n > 4096 ? n : 15728640;
  }();
  return v;
}

void fake_amcodec_set_signal(const std::string &signal);

namespace {

constexpr uint64_t kPtsBase = 100ull << 32;
constexpr int kPool = 16;
constexpr size_t kReorder = 6;
constexpr int64_t kIdleCompleteUs = 20000;
constexpr int64_t kIdleFlushUs = 50000;

std::string fields(const JsonObject &o)
{
  std::string s = o.str();
  return s.substr(1, s.size() - 2);
}

void kernel_write(const std::string &abs_path, const std::string &value)
{
  FILE *f = fopen(hw::sys_path(abs_path).c_str(), "w");
  if (!f)
    return;
  fputs(value.c_str(), f);
  fputc('\n', f);
  fclose(f);
}

struct Frame {
  uint64_t pts = 0;
  size_t bytes = 0;
};

struct OutFrame {
  uint32_t index = 0;
  uint64_t pts = 0;
};

struct FakeDecoder {
  std::mutex m;
  bool open = false;
  CodecInitParams params;
  int size = 0;
  int64_t data_len = 0;
  int64_t header_bytes = 0;
  bool started = false;
  std::deque<Frame> pending;  // decode order, last one may still grow
  std::vector<Frame> reorder;
  std::deque<OutFrame> out;   // decoded, waiting for DQBUF
  bool taken = false;  // a picture has been dequeued since the decoder opened
  std::deque<OutFrame> held;  // dequeued by the player, in dequeue order
  uint32_t next_index = 331672;
  int64_t last_write = 0;
  uint64_t decoded = 0;
  bool signalled = false;
  std::string signal = "sdr";

  int pre_decode_level()
  {
    int64_t v = 0;
    if (params.dec_mode != 2 || !hw::read_int("/sys/module/amvdec_h265/parameters/pre_decode_buf_level", &v))
      return 0;
    return static_cast<int>(v);
  }

  void step()
  {
    if (!open)
      return;
    int64_t now = mono_us();
    bool stream = params.dec_mode == 2;
    size_t complete = pending.size();
    if (stream && complete > 0 && now - last_write < kIdleCompleteUs)
      complete--;
    if (stream && !started && data_len >= std::max(1, pre_decode_level()))
      started = true;
    if (!stream)
      started = true;
    while (started && complete > 0 && reorder.size() + out.size() + held.size() < static_cast<size_t>(kPool)) {
      Frame f = pending.front();
      pending.pop_front();
      complete--;
      data_len -= static_cast<int64_t>(f.bytes) + header_bytes;
      header_bytes = 0;
      if (data_len < 0)
        data_len = 0;
      reorder.push_back(f);
      decoded++;
    }
    // the tail of the stream (or a pause in feeding) lets the last frames out
    bool idle = now - last_write >= kIdleFlushUs;
    while (!reorder.empty() && (reorder.size() > kReorder || (complete == 0 && idle))) {
      auto it = std::min_element(reorder.begin(), reorder.end(),
                                 [](const Frame &a, const Frame &b) { return a.pts < b.pts; });
      out.push_back({next_index++, it->pts});
      reorder.erase(it);
    }
  }
};

FakeDecoder &dec()
{
  static FakeDecoder d;
  return d;
}

class FakeAmCodec final : public AmCodec {
 public:
  ~FakeAmCodec() override { close(); }

  int init(const CodecInitParams &p, std::string *handles) override
  {
    FakeDecoder &d = dec();
    std::lock_guard<std::mutex> l(d.m);
    if (d.open) {
      hw::fake_record("amcodec", fields(JsonObject().add("op", "codec_init").add("error", "busy")));
      return -1;
    }
    d.open = true;
    mine_ = true;
    d.params = p;
    d.size = fake_vbuf_size();
    d.data_len = d.header_bytes = 0;
    d.taken = false;
    d.started = false;
    d.pending.clear();
    d.reorder.clear();
    d.out.clear();
    d.held.clear();
    d.decoded = 0;
    d.signalled = false;
    std::string h;
    if (p.video_type == 11)  // VFORMAT_HEVC
      h = p.dec_mode == 2 ? "/dev/amstream_dves_hevc" : "/dev/amstream_dves_hevc_frame";
    else
      h = p.dec_mode == 0 ? "/dev/amstream_vbuf" : "/dev/amstream_vframe";
    if (handles)
      *handles = h + ", cntl /dev/amvideo";
    hw::fake_record("amcodec", fields(JsonObject()
                                          .add("op", "codec_init")
                                          .add("video_type", vformat_name(p.video_type))
                                          .add("format", p.format)
                                          .add("width", p.width)
                                          .add("height", p.height)
                                          .add("rate", p.rate)
                                          .add("ratio", static_cast<int64_t>(p.ratio))
                                          .add("ratio64", static_cast<int64_t>(p.ratio64))
                                          .add("param", static_cast<int64_t>(p.param))
                                          .add("dec_mode", dec_mode_name(p.dec_mode))
                                          .add("video_path", p.video_path)
                                          .add("dv_enable", p.dv_enable)
                                          .add("stream_type", "ES_VIDEO")
                                          .add("handle", h)));
    return 0;
  }

  int write(const uint8_t *, int len) override
  {
    FakeDecoder &d = dec();
    std::lock_guard<std::mutex> l(d.m);
    if (!d.open) {
      errno = EBADF;
      return -1;
    }
    d.step();
    int64_t free = d.size - d.data_len;
    if (free <= 0) {
      errno = EAGAIN;
      return -1;
    }
    int n = static_cast<int>(std::min<int64_t>(len, free));
    d.data_len += n;
    if (d.pending.empty() && d.reorder.empty() && d.out.empty() && d.decoded == 0)
      d.header_bytes += n;
    else if (!d.pending.empty())
      d.pending.back().bytes += static_cast<size_t>(n);
    else
      d.header_bytes += n;  // bytes before the next checkin (a header after reset)
    d.last_write = mono_us();
    hw::fake_record("amcodec", fields(JsonObject().add("op", "write").add("bytes", n).add("of", len)));
    return n;
  }

  int checkin_pts_us64(uint64_t pts) override
  {
    FakeDecoder &d = dec();
    std::lock_guard<std::mutex> l(d.m);
    if (!d.open)
      return -1;
    d.step();
    d.pending.push_back({pts, 0});
    hw::fake_record("amcodec", fields(JsonObject()
                                          .add("op", "checkin_pts")
                                          .add("pts_us", static_cast<int64_t>(pts - kPtsBase))));
    return 0;
  }

  int checkin_hdr10p(const uint8_t *, unsigned len) override
  {
    hw::fake_record("amcodec", fields(JsonObject().add("op", "checkin_hdr10p").add("bytes", len)));
    return 0;
  }

  int vbuf_state(VbufState *s) override
  {
    FakeDecoder &d = dec();
    std::lock_guard<std::mutex> l(d.m);
    d.step();
    s->size = d.size;
    s->data_len = static_cast<int>(d.data_len);
    s->free_len = static_cast<int>(d.size - d.data_len);
    return 0;
  }

  int pause() override { return op("codec_pause"); }

  int reset() override
  {
    FakeDecoder &d = dec();
    std::lock_guard<std::mutex> l(d.m);
    d.pending.clear();
    d.reorder.clear();
    d.out.clear();
    d.held.clear();
    d.data_len = d.header_bytes = 0;
    d.taken = false;
    d.started = false;
    hw::fake_record("amcodec", fields(JsonObject().add("op", "codec_reset")));
    return 0;
  }

  int close() override
  {
    if (!mine_)
      return 0;
    mine_ = false;
    FakeDecoder &d = dec();
    {
      std::lock_guard<std::mutex> l(d.m);
      d.open = false;
      d.pending.clear();
      d.reorder.clear();
      d.out.clear();
      d.held.clear();
      hw::fake_record("amcodec", fields(JsonObject().add("op", "codec_close").add("decoded", static_cast<int64_t>(d.decoded))));
    }
    fake_kms::video_stopped();
    kernel_write("/sys/class/amdolby_vision/dv_inst_status",
                 "dv inst status:\n[inst1]:mapped 0,valid 0,vd4,fmt NONE,0x0");
    return 0;
  }

  int set_cntl_mode(unsigned mode) override { return op("codec_set_cntl_mode", mode); }
  int set_video_delay_limited_ms(int ms) override { return op("codec_set_video_delay_limited_ms", ms); }
  int set_cntl_avthresh(unsigned t) override { return op("codec_set_cntl_avthresh", static_cast<int64_t>(t)); }
  int set_cntl_syncthresh(unsigned t) override { return op("codec_set_cntl_syncthresh", t); }

 private:
  static int op(const char *name, int64_t value = INT64_MIN)
  {
    JsonObject o;
    o.add("op", name);
    if (value != INT64_MIN)
      o.add("value", value);
    hw::fake_record("amcodec", fields(o));
    return 0;
  }

  bool mine_ = false;
};

class FakeFrameQueue final : public FrameQueue {
 public:
  int open() override
  {
    hw::fake_record("v4l", fields(JsonObject().add("op", "open").add("path", "/dev/video10").add(
                               "flags", "O_RDONLY|O_NONBLOCK")));
    open_ = true;
    return 0;
  }

  int dequeue(uint32_t *index, uint64_t *pts) override
  {
    FakeDecoder &d = dec();
    bool first = false;
    std::string signal;
    unsigned w = 0, h = 0;
    {
      std::lock_guard<std::mutex> l(d.m);
      if (!open_ || !d.open)
        return -EBADF;
      d.step();
      if (d.out.empty())
        return -EAGAIN;
      OutFrame f = d.out.front();
      d.out.pop_front();
      d.held.push_back(f);
      d.taken = true;
      *index = f.index;
      *pts = f.pts;
      if (!d.signalled) {
        d.signalled = first = true;
        signal = d.params.dv_enable ? "dv" : d.signal;
        w = d.params.width;
        h = d.params.height;
      }
    }
    hw::fake_record("v4l", fields(JsonObject()
                                      .add("op", "dqbuf")
                                      .add("index", static_cast<int64_t>(*index))
                                      .add("pts_us", static_cast<int64_t>(*pts - kPtsBase))));
    if (first) {
      fake_kms::video_started(signal);
      if (signal == "dv")
        kernel_write("/sys/class/amdolby_vision/dv_inst_status",
                     "dv inst status:\n[inst1]:mapped 1,valid 1,vd1,fmt DV," + std::to_string(w) + "x" +
                         std::to_string(h));
    }
    return 0;
  }

  int queue(uint32_t index, bool drop) override
  {
    FakeDecoder &d = dec();
    std::lock_guard<std::mutex> l(d.m);
    JsonObject o;
    o.add("op", "qbuf").add("index", static_cast<int64_t>(index)).add("drop", drop);
    if (d.held.empty() || d.held.front().index != index) {
      auto it = std::find_if(d.held.begin(), d.held.end(), [&](const OutFrame &f) { return f.index == index; });
      o.add("error", it == d.held.end() ? "unknown index" : "out of order");
      if (it != d.held.end())
        d.held.erase(it);
    } else {
      o.add("pts_us", static_cast<int64_t>(d.held.front().pts - kPtsBase));
      d.held.pop_front();
    }
    hw::fake_record("v4l", fields(o));
    return 0;
  }

  int queued_frames() override
  {
    FakeDecoder &d = dec();
    std::lock_guard<std::mutex> l(d.m);
    d.step();
    // Box: 0 until the first picture has been taken, however many are ready.
    if (!d.taken)
      return 0;
    return static_cast<int>(d.out.size() + d.reorder.size() + d.pending.size());
  }

  void close() override
  {
    if (open_)
      hw::fake_record("v4l", fields(JsonObject().add("op", "close")));
    open_ = false;
  }

 private:
  bool open_ = false;
};

}  // namespace

void fake_amcodec_set_signal(const std::string &signal)
{
  FakeDecoder &d = dec();
  std::lock_guard<std::mutex> l(d.m);
  d.signal = signal;
}

std::unique_ptr<AmCodec> create_fake_amcodec() { return std::make_unique<FakeAmCodec>(); }
std::unique_ptr<FrameQueue> create_fake_frame_queue() { return std::make_unique<FakeFrameQueue>(); }

}  // namespace maml
