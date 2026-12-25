// SPDX-License-Identifier: GPL-2.0-or-later
//
// The player behind the C API. Threads:
//   control  - runs every command in order, owns the state machine, opens
//              and closes the modules, emits state/position/output events;
//   demux    - reads packets into the per-stream queues;
//   video, audio, subtitle feeders - pop their queue and call the module;
//   events   - delivers events (EventQueue).
// Modules are called under one lock per module, so no module ever sees two
// calls at once (see the interface headers in src/internal).
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "audio_out.h"
#include "av_sync.h"
#include "display.h"
#include "events.h"
#include "hooks.h"
#include "options.h"
#include "packet_queue.h"
#include "state.h"
#include "subtitle_dec.h"
#include "../subs/external_subs.h"
#include "video_out.h"
#include "../demux/demuxer.h"

namespace maml {

// The lock around a module (video_, audio_) that its feed thread takes for
// every packet. The feed thread re-takes it right after it lets it go, and
// each hold can block up to kFeedTimeoutMs in feed()/write() while the
// module's buffer is full; std::mutex is not fair, so a control-thread
// command (pause, seek, stop, track switch) could wait for many rounds. On a
// loaded CPU a pause took 0.5 to 2.6 s that way while the audio played on
// (seen in the end-to-end tests). lock() is for everyone but the feed
// threads and goes first: lock_feeder() waits while a lock() is waiting.
class PriorityMutex {
public:
  void lock()
  {
    waiting_.fetch_add(1);
    m_.lock();
    waiting_.fetch_sub(1);
  }
  void unlock() { m_.unlock(); }
  void lock_feeder()
  {
    for (;;) {
      while (waiting_.load() > 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      m_.lock();
      if (waiting_.load() == 0)
        return;
      m_.unlock();
    }
  }

private:
  std::mutex m_;
  std::atomic<int> waiting_{0};
};

// Holds a PriorityMutex as a feed thread.
class FeederLock {
public:
  explicit FeederLock(PriorityMutex &m) : m_(m) { m_.lock_feeder(); }
  ~FeederLock() { m_.unlock(); }
  FeederLock(const FeederLock &) = delete;
  FeederLock &operator=(const FeederLock &) = delete;

private:
  PriorityMutex &m_;
};

class Player final : public PlayerHooks {
 public:
  Player(int drm_fd, maml_event_cb cb, void *user);
  ~Player() override;

  int open(const char *url, const char *headers_json, int64_t start_ms, const char *options_json);
  int play();
  int pause();
  int seek(int64_t position_ms);
  int stop();
  int set_audio_track(int stream_index);
  int set_subtitle_track(int stream_index);
  int set_video_rect(int x, int y, int w, int h);
  int set_speed(double speed);
  int set_audio_delay_ms(int ms);
  int set_ui_visible(bool visible);
  std::string state_json();

  // PlayerHooks
  void update_output(const std::string &key, const std::string &json_value) override;
  void update_video_info(const VideoInfo &info) override;
  void on_video_frame(int64_t pts_us, int64_t mono_us, bool dropped) override;
  void on_error(int code, const std::string &message, bool recoverable) override;
  void emit_event(const std::string &json) override;

 private:
  struct OpenRequest {
    std::string url;
    HeaderList headers;
    int64_t start_ms = 0;
    PlayerOptions options;
  };

  // ---- control thread
  void control_loop();
  void post(std::function<void()> fn);
  void post_sync(std::function<void()> fn);
  void do_open(const OpenRequest &req);
  void do_stop();
  void do_fatal(int code, const std::string &message);
  void do_play();
  void do_pause();
  void do_seek(int64_t position_ms);
  void do_set_audio(int index);
  void do_set_subtitle(int index);
  void reposition_parked(int64_t position_ms);
  void teardown(bool played_out = false);
  void release_kept_display();
  void tick();
  void check_display(int64_t now);
  void enter_state(State s, const char *reason = nullptr);
  void pause_outputs(bool paused);
  bool preroll_done();
  int open_video(const AVCodecParameters *cp, AVRational time_base, int64_t start_us);
  void set_video_info(const VideoInfo &info);
  const TrackInfo *track(int index) const;
  int open_audio_stream(int index);
  int open_audio(int index, const AVCodecParameters *cp, AVRational time_base);
  int open_subtitle(int index);
  void close_audio();
  void close_subtitle();
  ModuleContext module_context();

  // ---- demux and feeder threads
  void start_threads();
  void stop_threads();
  void demux_loop();
  void video_feed_loop();
  void audio_feed_loop();
  void subtitle_feed_loop();
  bool queues_full();
  // A live source replaced a stream (Packet::format): waits until the packet
  // is due, then has the control thread open the module for it. False when the
  // packet was flushed or playback stops.
  bool follow_format(const Packet &p, PacketQueue &q, std::atomic<const StreamFormat *> &open_format, bool video);
  void do_open_format(std::shared_ptr<const StreamFormat> f, int serial, int64_t start_us, bool video);
  // Holds the demux thread at a safe point. interrupt: abort a blocking
  // read (before a seek; the read position is thrown away anyway).
  void park_demux(bool interrupt);
  void unpark_demux();

  // ---- events
  void emit_state(const char *reason = nullptr);
  void emit_position();
  void emit_tracks();
  void emit_video();
  void emit_output_if_due(bool force);
  void emit_subtitle_cues(int stream, std::vector<SubtitleCue> &cues);
  // External subtitle tracks (options "external_subtitles"): numbered from
  // ext_base_ on, after the container's streams.
  void load_external_subtitles(const std::string &http_headers);
  bool is_external(int index) const
  {
    return index >= ext_base_ && index - ext_base_ < static_cast<int>(ext_subs_.size());
  }
  int demux_sub() const { return is_external(sub_index_) ? -1 : sub_index_.load(); }
  void emit_error(int code, const std::string &message, bool recoverable);
  int64_t to_title_ms(int64_t media_us) const;
  int64_t position_us();
  void refresh_snapshot();

  // ---- fixed
  const int drm_fd_;
  EventQueue events_;

  // ---- control thread state
  std::thread control_;
  std::mutex cmd_m_;
  std::condition_variable cmd_cv_;
  std::deque<std::function<void()>> cmds_;
  bool quit_ = false;

  StateMachine sm_;
  PlayerOptions opts_;
  std::string url_;
  Demuxer demux_;
  std::vector<TrackInfo> tracks_;  // the demuxer's, for the control thread
  // Changed by the control thread, read by the demux and feeder threads.
  std::atomic<int> video_index_{-1}, audio_index_{-1}, sub_index_{-1};
  int64_t start_us_ = 0;
  int64_t duration_ms_ = -1;
  int64_t seek_target_us_ = kNoPts;  // media time asked for (open or seek)
  int64_t buffering_since_ = 0;
  int64_t last_position_emit_ = 0;
  int64_t last_sync_poll_ = 0;
  // The display left HDMI while a title is open (check_display).
  bool display_lost_ = false;
  int display_lost_polls_ = 0;
  int64_t last_display_poll_ = 0;
  int64_t display_back_at_ = 0;    // first poll that saw it again; 0: not yet
  int64_t display_ready_at_ = 0;   // the mode is set, HDMI settles until then; 0: not set
  double speed_ = 1.0;
  int64_t audio_delay_us_ = 0;
  bool rect_set_ = false;
  bool ui_visible_ = false;
  int rect_[4] = {0, 0, 0, 0};
  VideoInfo video_info_;
  bool have_video_info_ = false;

  // ---- modules (pointers change only on the control thread, under the lock)
  std::unique_ptr<AvSync> sync_;
  std::unique_ptr<Display> display_;
  // The last title's, still in its mode, until the next one opens or the time is up
  std::unique_ptr<Display> kept_display_;
  int kept_drm_fd_ = -1;
  int64_t kept_until_ = 0;
  PriorityMutex video_m_, audio_m_;
  std::mutex sub_m_;
  // What the modules are open for; null: the format of the title's header.
  std::shared_ptr<const StreamFormat> video_format_, audio_format_;
  std::atomic<const StreamFormat *> video_open_format_{nullptr}, audio_open_format_{nullptr};
  // The parameters the modules point to: copies, because the demuxer changes
  // its own while a live title plays.
  StreamFormat video_par_, audio_par_;
  std::unique_ptr<VideoOut> video_;
  std::unique_ptr<AudioOut> audio_;
  std::unique_ptr<SubtitleDec> subs_;
  std::vector<std::unique_ptr<ExternalSubtitleTrack>> ext_subs_;  // changed only by the control thread
  int ext_base_ = 0;
  ExternalSubtitleTrack *ext_active_ = nullptr;  // under sub_m_
  int64_t ext_seek_us_ = 0;                       // under sub_m_: the last open or seek target
  int ext_stream_ = -1;                           // under sub_m_: the index of ext_active_
  std::atomic<bool> ext_abort_{false};

  // ---- queues and threads
  PacketQueue vq_, aq_, sq_;
  std::atomic<bool> running_{false};
  std::thread demux_thread_, video_thread_, audio_thread_, sub_thread_;
  std::mutex demux_m_;
  std::condition_variable demux_cv_;
  bool park_req_ = false;
  bool parked_ = false;
  std::atomic<bool> demux_eof_{false};
  int video_eos_serial_ = -1, audio_eos_serial_ = -1;
  std::atomic<bool> audio_muted_{false};  // speed != 1: audio packets are dropped
  // Audio packets ending before this media time are dropped (open or seek
  // target); kNoPts: none.
  std::atomic<int64_t> audio_start_us_{kNoPts};
  // True from an open or seek until the clock reaches seek_target_us_.
  std::atomic<bool> settling_{false};

  // ---- hooks state (any thread)
  std::mutex out_m_;
  std::map<std::string, std::string> output_;
  bool output_dirty_ = false;
  int64_t last_output_emit_ = 0;
  std::atomic<uint64_t> frames_shown_{0}, frames_dropped_{0};
  std::atomic<int64_t> last_frame_pts_{kNoPts};

  // ---- snapshot for maml_get_state_json (any thread)
  std::mutex snap_m_;
  std::string snapshot_;
  std::atomic<int> api_state_{static_cast<int>(State::Idle)};
};

}  // namespace maml
