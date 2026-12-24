// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test fake: a stand-in for this module, kept in test/ so the
// core tests do not depend on the real module (which needs the box).
// The library itself builds the module from src/; this file is linked only
// into the tests.
#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <set>
#include <thread>

#include "av_sync.h"
#include "display.h"
#include "json.h"
#include "log.h"
#include "video_out.h"

namespace maml {
namespace {

constexpr size_t kCapacity = 16;
constexpr size_t kReorder = 4;  // frames held before the first release, as a decoder's reorder delay

class StubVideoOut final : public VideoOut {
 public:
  ~StubVideoOut() override { close(); }

  int open(const VideoParams &p, const ModuleContext &ctx) override
  {
    params_ = p;
    ctx_ = ctx;
    double fps = p.info.frame_rate.den && p.info.frame_rate.num ? av_q2d(p.info.frame_rate) : 24000.0 / 1001;
    frame_us_ = static_cast<int64_t>(1000000 / fps);
    MAML_LOGW("video", "FAKE video output: %s %dx%d %.3f fps, dv_profile %d el %d fel %d (%s), policy %s; nothing is "
                       "decoded",
              p.info.codec.c_str(), p.info.width, p.info.height, fps, p.info.dv.profile, p.info.dv.el_present,
              p.info.fel, p.info.fel_source.c_str(), dv_policy_name(p.dv_policy));
    if (ctx_.hooks) {
      ctx_.hooks->update_output("decoder", json_quote("stub"));
      ctx_.hooks->update_output("dv_inst_status", json_quote("stub"));
    }
    quit_ = false;
    thread_ = std::thread([this] { loop(); });
    return kOk;
  }

  int feed(const Packet &pkt, int timeout_ms) override
  {
    std::unique_lock<std::mutex> l(m_);
    if (!cv_.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return frames_.size() < kCapacity || quit_; }))
      return kErrAgain;
    int64_t pts = pkt.pts_us != kNoPts ? pkt.pts_us : pkt.dts_us;
    if (pts != kNoPts)
      frames_.insert(pts);
    stats_.packets_fed++;
    stats_.frames_decoded++;
    cv_.notify_all();
    return kOk;
  }

  void feed_eos() override
  {
    std::lock_guard<std::mutex> l(m_);
    eos_ = true;
    cv_.notify_all();
  }

  bool drained() override
  {
    std::lock_guard<std::mutex> l(m_);
    return eos_ && frames_.empty();
  }

  void flush(int64_t) override
  {
    std::lock_guard<std::mutex> l(m_);
    frames_.clear();
    eos_ = false;
    cv_.notify_all();
  }

  void pause(bool paused) override
  {
    std::unique_lock<std::mutex> l(m_);
    // As the real module: the start waits up to 2 s for the first picture,
    // and the decoder needs this many packets before it gives one.
    const char *need = getenv("MAML_FAKE_START_PACKETS");
    if (!paused && need)
      cv_.wait_for(l, std::chrono::seconds(2),
                   [&] { return quit_ || stats_.packets_fed >= static_cast<uint64_t>(atoi(need)); });
    paused_ = paused;
    cv_.notify_all();
  }

  int set_rect(int x, int y, int w, int h) override
  {
    return ctx_.display ? ctx_.display->set_rect(x, y, w, h) : kOk;
  }

  int set_speed(double) override { return kOk; }

  void close() override
  {
    {
      std::lock_guard<std::mutex> l(m_);
      quit_ = true;
      cv_.notify_all();
    }
    if (thread_.joinable())
      thread_.join();
  }

  VideoStats stats() override
  {
    std::lock_guard<std::mutex> l(m_);
    VideoStats s = stats_;
    s.buffered_us = static_cast<int64_t>(frames_.size()) * frame_us_;
    s.buffer_level_percent = static_cast<int>(frames_.size() * 100 / kCapacity);
    return s;
  }

 private:
  void loop()
  {
    std::unique_lock<std::mutex> l(m_);
    bool mode_set = false;
    while (!quit_) {
      bool ready = !paused_ && !frames_.empty() && (frames_.size() >= kReorder || eos_);
      if (!ready) {
        cv_.wait_for(l, std::chrono::milliseconds(20));
        continue;
      }
      if (!mode_set && ctx_.display) {
        mode_set = true;
        l.unlock();
        ctx_.display->set_mode_for_video(params_.info);
        l.lock();
        continue;
      }
      int64_t pts = *frames_.begin();
      int64_t now = mono_us(), at = now;
      AvSync::Decision d = ctx_.sync ? ctx_.sync->schedule_frame(pts, frame_us_, now, &at) : AvSync::Decision::Release;
      if (d == AvSync::Decision::Wait) {
        int64_t wait = std::clamp<int64_t>(at - now, 1000, 20000);
        cv_.wait_for(l, std::chrono::microseconds(wait));
        continue;
      }
      frames_.erase(frames_.begin());
      bool dropped = d == AvSync::Decision::Drop;
      if (dropped)
        stats_.frames_dropped++;
      else
        stats_.frames_released++;
      stats_.last_pts_us = pts;
      cv_.notify_all();
      l.unlock();
      int64_t t = mono_us();
      if (ctx_.sync)
        ctx_.sync->frame_released(pts, t, dropped);
      if (ctx_.hooks)
        ctx_.hooks->on_video_frame(pts, t, dropped);
      l.lock();
    }
  }

  VideoParams params_;
  ModuleContext ctx_;
  int64_t frame_us_ = 41708;
  std::mutex m_;
  std::condition_variable cv_;
  std::multiset<int64_t> frames_;
  bool paused_ = true;
  bool eos_ = false;
  bool quit_ = false;
  VideoStats stats_;
  std::thread thread_;
};

}  // namespace

std::unique_ptr<VideoOut> create_video_out()
{
  return std::make_unique<StubVideoOut>();
}

}  // namespace maml
