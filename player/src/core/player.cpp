// SPDX-License-Identifier: GPL-2.0-or-later
#include "player.h"

#include <pthread.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <future>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include "json.h"
#include "log.h"

namespace maml {

static const char *TAG = "core";

// Feeders hand a packet to a module with this timeout, so a flush or stop
// waits at most this long for the module lock.
static constexpr int kFeedTimeoutMs = 40;
// Underrun: the video packet queue is empty and the decoder holds less.
static constexpr int64_t kUnderrunUs = 200000;
static constexpr int64_t kPositionPeriodUs = 250000;
static constexpr int64_t kOutputPeriodUs = 500000;
static constexpr int64_t kDisplayPollUs = 250000;
static constexpr int64_t kKeepDisplayUs = 1500000;  // how long the mode stays for a next title; the app needs about 0.4 s
static constexpr int64_t kNewSourceLateUs = 1000000;  // see follow_format
static constexpr int64_t kDisplayBackUs = 10000000;  // how long a returning display may take to list its modes

Player::Player(int drm_fd, maml_event_cb cb, void *user) : drm_fd_(drm_fd), events_(cb, user)
{
  auto wake = [this] { demux_cv_.notify_all(); };
  vq_.set_on_space(wake);
  aq_.set_on_space(wake);
  sq_.set_on_space(wake);
  refresh_snapshot();
  control_ = std::thread([this] { control_loop(); });
}

Player::~Player()
{
  stop();
  {
    std::lock_guard<std::mutex> l(cmd_m_);
    quit_ = true;
  }
  cmd_cv_.notify_all();
  if (control_.joinable())
    control_.join();
  release_kept_display();
  events_.shutdown();
}

// ---------------------------------------------------------------- control thread

void Player::post(std::function<void()> fn)
{
  {
    std::lock_guard<std::mutex> l(cmd_m_);
    cmds_.push_back(std::move(fn));
  }
  cmd_cv_.notify_all();
}

void Player::post_sync(std::function<void()> fn)
{
  if (control_.get_id() == std::this_thread::get_id()) {
    fn();
    return;
  }
  std::promise<void> done;
  std::future<void> f = done.get_future();
  post([&] {
    fn();
    done.set_value();
  });
  f.wait();
}

void Player::control_loop()
{
  pthread_setname_np(pthread_self(), "maml-control");
  for (;;) {
    std::function<void()> fn;
    {
      std::unique_lock<std::mutex> l(cmd_m_);
      cmd_cv_.wait_for(l, std::chrono::milliseconds(20), [&] { return quit_ || !cmds_.empty(); });
      if (quit_ && cmds_.empty())
        break;
      if (!cmds_.empty()) {
        fn = std::move(cmds_.front());
        cmds_.pop_front();
      }
    }
    if (fn)
      fn();
    tick();
  }
}

ModuleContext Player::module_context()
{
  ModuleContext c;
  c.drm_fd = drm_fd_;
  c.shell_owns_drm = drm_fd_ >= 0 && !opts_.standalone;
  c.hooks = this;
  c.sync = sync_.get();
  c.display = display_.get();
  c.options = &opts_;
  return c;
}

void Player::enter_state(State s, const char *reason)
{
  if (!sm_.go(s))
    return;
  api_state_ = static_cast<int>(s);
  MAML_LOGI(TAG, "state %s%s%s", state_name(s), reason ? " " : "", reason ? reason : "");
  if (s == State::Buffering)
    buffering_since_ = mono_us();
  // The snapshot first: a receiver that calls maml_get_state_json on the
  // state event must see the new state.
  refresh_snapshot();
  if (s != State::Idle)
    emit_state(reason);
}

void Player::do_open(const OpenRequest &req)
{
  if (sm_.state() != State::Idle)
    do_stop();

  opts_ = req.options;
  url_ = req.url;
  sm_.set_want_play(opts_.autoplay);
  speed_ = 1.0;
  audio_muted_ = false;
  have_video_info_ = false;
  video_info_ = VideoInfo();
  frames_shown_ = frames_dropped_ = 0;
  last_frame_pts_ = kNoPts;
  {
    std::lock_guard<std::mutex> l(out_m_);
    output_.clear();
    output_dirty_ = false;
  }
  enter_state(State::Opening);

  Demuxer::Config cfg;
  cfg.url = req.url;
  cfg.headers = req.headers;
  cfg.user_agent = opts_.user_agent;
  cfg.network_timeout_ms = opts_.network_timeout_ms;
  demux_.set_abort(false);
  int r = demux_.open(cfg);
  if (r != kOk) {
    do_fatal(r, "cannot open " + redact_url(req.url));
    return;
  }
  start_us_ = demux_.start_us();
  duration_ms_ = demux_.duration_ms();
  emit_event(JsonObject().add("type", "duration").add("ms", duration_ms_).str());

  load_external_subtitles(headers_to_http(req.headers));

  video_format_.reset();
  audio_format_.reset();
  video_open_format_ = audio_open_format_ = nullptr;
  video_index_ = demux_.video_index();
  int audio = -1;
  const TrackInfo *at = demux_.track(opts_.audio_index);
  if (opts_.audio_index >= 0 && at && at->type == AVMEDIA_TYPE_AUDIO)
    audio = opts_.audio_index;
  else {
    if (opts_.audio_index >= 0)
      MAML_LOGW(TAG, "audio stream %d does not exist; using the default track", opts_.audio_index);
    audio = demux_.default_audio_index();
  }
  int sub = -1;
  const TrackInfo *st = demux_.track(opts_.subtitle_index);
  if (opts_.subtitle_index >= 0) {
    if ((st && st->type == AVMEDIA_TYPE_SUBTITLE) || is_external(opts_.subtitle_index))
      sub = opts_.subtitle_index;
    else
      MAML_LOGW(TAG, "subtitle stream %d does not exist; subtitles off", opts_.subtitle_index);
  }
  if (audio >= 0 && demux_.ensure_audio_profile(audio) == MAML_ERR_STATE) {
    do_fatal(MAML_ERR_STATE, "open aborted");
    return;
  }
  audio_index_ = audio;
  sub_index_ = sub;
  tracks_ = demux_.tracks();
  demux_.select(audio, demux_sub());
  emit_tracks();
  if (video_index_ >= 0) {
    set_video_info(demux_.video_info());
  }
  if (opts_.probe_only) {
    demux_.close();
    enter_state(State::Ended, "probed");
    return;
  }

  // Modules. All of them start paused.
  seek_target_us_ = req.start_ms * 1000 + start_us_;
  sync_ = create_av_sync();
  sync_->reset(seek_target_us_);
  sync_->set_paused(true);
  sync_->set_speed(1.0);
  sync_->set_audio_delay_us(audio_delay_us_);
  bool reused = kept_display_ && video_index_ >= 0 && kept_drm_fd_ == drm_fd_;
  if (reused)
    display_ = std::move(kept_display_);
  else
    release_kept_display();
  if (!display_)
    display_ = create_display();
  display_lost_ = false;
  display_lost_polls_ = 0;
  display_back_at_ = display_ready_at_ = 0;
  if (reused)
    display_->reuse(module_context());
  else if (display_->open(module_context()) != kOk)
    MAML_LOGW(TAG, "display open failed; continuing");

  if (video_index_ >= 0) {
    AVStream *vs = demux_.stream(video_index_);
    r = open_video(vs->codecpar, vs->time_base, seek_target_us_);
    if (r != kOk) {
      do_fatal(r, "video output open failed");
      return;
    }
  }
  if (audio_index_ >= 0 && open_audio_stream(audio_index_) != kOk) {
    audio_index_ = -1;
    demux_.select(-1, demux_sub());
  }
  if (sub_index_ >= 0 && open_subtitle(sub_index_) != kOk) {
    sub_index_ = -1;
    demux_.select(audio_index_, -1);
  }

  if (req.start_ms > 0 || demux_.probed()) {
    if (demux_.seek_ms(req.start_ms) != kOk)
      emit_error(MAML_ERR_IO, "seek to the start position failed; playing from the beginning", true);
  }
  demux_eof_ = false;
  audio_start_us_ = seek_target_us_;
  settling_ = true;
  start_threads();
  enter_state(State::Buffering);
  emit_position();
}

void Player::set_video_info(const VideoInfo &info)
{
  video_info_ = info;
  if (opts_.dv == DvPolicy::Fel && video_info_.dv.el_present)
    video_info_.fel = true;
  if (opts_.dv == DvPolicy::Mel || opts_.dv == DvPolicy::Off)
    video_info_.fel = false;
  have_video_info_ = true;
  emit_video();
}

int Player::open_video(const AVCodecParameters *cp, AVRational time_base, int64_t start_us)
{
  // Only called while no video module is open.
  int r = avcodec_parameters_copy(video_par_.codecpar, cp);
  if (r < 0)
    return MAML_ERR_DEVICE;
  VideoParams vp;
  vp.stream_index = video_index_;
  vp.codecpar = video_par_.codecpar;
  vp.time_base = time_base;
  vp.info = video_info_;
  vp.dv_policy = opts_.dv;
  vp.start_pts_us = start_us;
  std::unique_ptr<VideoOut> v = create_video_out();
  r = v->open(vp, module_context());
  if (r != kOk) {
    v->close();
    return r;
  }
  if (rect_set_)
    v->set_rect(rect_[0], rect_[1], rect_[2], rect_[3]);
  v->set_ui_visible(ui_visible_);
  std::lock_guard<PriorityMutex> l(video_m_);
  video_ = std::move(v);
  return kOk;
}

int Player::open_audio_stream(int index)
{
  AVStream *as = demux_.stream(index);
  return open_audio(index, as->codecpar, as->time_base);
}

int Player::open_audio(int index, const AVCodecParameters *cp, AVRational time_base)
{
  // Only called while no audio module is open.
  int r = avcodec_parameters_copy(audio_par_.codecpar, cp);
  if (r < 0)
    return MAML_ERR_DEVICE;
  AudioParams ap;
  ap.stream_index = index;
  ap.codecpar = audio_par_.codecpar;
  ap.time_base = time_base;
  ap.passthrough = opts_.passthrough;
  ap.device_override = opts_.audio_device;
  std::unique_ptr<AudioOut> a = create_audio_out();
  r = a->open(ap, module_context());
  if (r != kOk) {
    a->close();
    emit_error(r, "audio output open failed for stream " + std::to_string(index) + "; playing without audio", true);
    sync_->set_audio(nullptr);
    return r;
  }
  a->pause(true);
  {
    std::lock_guard<PriorityMutex> l(audio_m_);
    audio_ = std::move(a);
  }
  sync_->set_audio(audio_muted_ ? nullptr : audio_.get());
  return kOk;
}

const TrackInfo *Player::track(int index) const
{
  for (const TrackInfo &t : tracks_)
    if (t.index == index)
      return &t;
  return nullptr;
}

void Player::close_audio()
{
  if (sync_)
    sync_->set_audio(nullptr);
  std::lock_guard<PriorityMutex> l(audio_m_);
  if (audio_) {
    audio_->close();
    audio_.reset();
  }
}

int Player::open_subtitle(int index)
{
  if (is_external(index)) {
    ExternalSubtitleTrack *t = ext_subs_[static_cast<size_t>(index - ext_base_)].get();
    int64_t pos = settling_ || position_us() == kNoPts ? seek_target_us_ : position_us();
    int r = t->start(pos == kNoPts ? start_us_ : pos, video_info_.width, video_info_.height, module_context());
    if (r != kOk) {
      emit_error(r, "external subtitle track " + std::to_string(index) + " cannot be decoded", true);
      return r;
    }
    {
      std::lock_guard<std::mutex> l(sub_m_);
      ext_active_ = t;
      ext_stream_ = index;
      ext_seek_us_ = pos == kNoPts ? start_us_ : pos;
    }
    if (!t->ass_header().empty())
      emit_event(JsonObject().add("type", "subtitle_text").add("stream", index).add("header", t->ass_header()).str());
    return kOk;
  }
  AVStream *ss = demux_.stream(index);
  SubtitleParams sp;
  sp.stream_index = index;
  sp.codecpar = ss->codecpar;
  sp.time_base = ss->time_base;
  sp.video_width = video_info_.width;
  sp.video_height = video_info_.height;
  std::unique_ptr<SubtitleDec> s = create_subtitle_dec();
  int r = s->open(sp, module_context());
  if (r != kOk) {
    s->close();
    emit_error(r, "subtitle stream " + std::to_string(index) + " cannot be decoded", true);
    return r;
  }
  {
    std::lock_guard<std::mutex> l(sub_m_);
    subs_ = std::move(s);
  }
  // ASS/SSA: the script header (styles) goes to the renderer once.
  AVCodecID id = ss->codecpar->codec_id;
  if ((id == AV_CODEC_ID_ASS || id == AV_CODEC_ID_SSA) && ss->codecpar->extradata_size > 0) {
    std::string header(reinterpret_cast<const char *>(ss->codecpar->extradata),
                       static_cast<size_t>(ss->codecpar->extradata_size));
    emit_event(JsonObject().add("type", "subtitle_text").add("stream", index).add("header", header).str());
  }
  return kOk;
}

void Player::close_subtitle()
{
  std::lock_guard<std::mutex> l(sub_m_);
  if (subs_) {
    subs_->close();
    subs_.reset();
  }
  if (ext_active_) {
    ext_active_->stop();
    ext_active_ = nullptr;
  }
}

void Player::load_external_subtitles(const std::string &http_headers)
{
  ext_subs_.clear();
  ext_base_ = 0;
  for (const TrackInfo &t : demux_.tracks())
    ext_base_ = std::max(ext_base_, t.index + 1);
  std::vector<ExternalSubtitleSpec> specs;
  std::string error;
  if (!parse_external_subtitles(&opts_.external_subtitles, specs, &error))
    return;  // checked by parse_options already
  ext_abort_ = false;
  for (size_t i = 0; i < specs.size(); i++) {
    auto t = std::make_unique<ExternalSubtitleTrack>();
    int r = t->load(specs[i], http_headers, opts_.network_timeout_ms, start_us_, &ext_abort_);
    if (r != kOk) {
      // The track keeps its index (the receiver numbered its list from the
      // options) but is not listed and cannot be selected.
      emit_error(r, "external subtitles " + std::to_string(i) + " cannot be read: " + redact_url(specs[i].url), true);
    }
    ext_subs_.push_back(std::move(t));
  }
}

// Stops the threads and closes every module, putting back what they
// changed. No event. played_out: the title ended by itself, so another one may
// follow at once; the display then keeps its mode for a moment (tick).
void Player::teardown(bool played_out)
{
  stop_threads();
  {
    std::lock_guard<PriorityMutex> l(video_m_);
    if (video_) {
      video_->close();
      video_.reset();
    }
  }
  if (display_ && played_out && display_->keep_mode()) {
    kept_display_ = std::move(display_);
    kept_drm_fd_ = drm_fd_;
    kept_until_ = mono_us() + kKeepDisplayUs;
  } else if (display_) {
    display_->restore();
    display_->close();
    display_.reset();
  }
  close_audio();
  close_subtitle();
  ext_subs_.clear();
  sync_.reset();
  demux_.close();
  vq_.flush();
  aq_.flush();
  sq_.flush();
  video_index_ = audio_index_ = sub_index_ = -1;
}

void Player::release_kept_display()
{
  if (!kept_display_)
    return;
  kept_display_->restore();
  kept_display_->close();
  kept_display_.reset();
}

void Player::do_stop()
{
  State s = sm_.state();
  if (s == State::Idle)
    return;
  teardown(s == State::Ended);
  if (s != State::Ended)
    enter_state(State::Ended, "stopped");
  else
    emit_state("stopped");
  enter_state(State::Idle);
  demux_.set_abort(false);
}

void Player::do_fatal(int code, const std::string &message)
{
  emit_error(code, message, false);
  teardown();
  enter_state(State::Error);
}

void Player::pause_outputs(bool paused)
{
  if (sync_)
    sync_->set_paused(paused);
  if (paused) {
    std::lock_guard<PriorityMutex> l(video_m_);
    if (video_)
      video_->pause(true);
  } else if (video_) {
    // Without the lock: the start waits for the first picture, and the
    // decoder may still need packets from the queue to give one. Only this
    // thread sets and clears video_.
    video_->pause(false);
  }
  std::lock_guard<PriorityMutex> l(audio_m_);
  if (audio_)
    audio_->pause(paused);
}

void Player::do_play()
{
  sm_.set_want_play(true);
  switch (sm_.state()) {
  case State::Paused:
    if (display_lost_)
      break;  // plays when the display is back (check_display)
    pause_outputs(false);
    enter_state(State::Playing);
    break;
  case State::Ended:
    do_seek(0);
    break;
  default:
    break;  // buffering ends in playing now
  }
  refresh_snapshot();
}

void Player::do_pause()
{
  sm_.set_want_play(false);
  if (sm_.state() == State::Playing) {
    pause_outputs(true);
    enter_state(State::Paused);
    emit_position();
  }
  refresh_snapshot();
}

// The demux thread is parked. Flushes every queue and module, seeks, and
// goes back to buffering.
void Player::reposition_parked(int64_t position_ms)
{
  if (duration_ms_ > 0 && position_ms > duration_ms_)
    position_ms = duration_ms_;
  if (position_ms < 0)
    position_ms = 0;
  vq_.flush();
  aq_.flush();
  sq_.flush();
  // The file first (about 100 ms over NFS), the decoder reset after it. From
  // the reset to the next picture the enhancement layer is off while the Dolby
  // Vision core still composes with it, and some TVs mute the whole picture for
  // 0.8 s when that lasts six frames (measured: five never, six always).
  pause_outputs(true);
  demux_.set_abort(false);
  if (demux_.seek_ms(position_ms) != kOk)
    emit_error(MAML_ERR_IO, "seek failed", true);
  demux_eof_ = false;
  seek_target_us_ = position_ms * 1000 + start_us_;
  if (sync_) {
    sync_->reset(seek_target_us_);
    sync_->set_paused(true);
  }
  {
    std::lock_guard<PriorityMutex> l(video_m_);
    if (video_) {
      video_->pause(true);
      video_->flush(seek_target_us_);
    }
  }
  {
    std::lock_guard<PriorityMutex> l(audio_m_);
    if (audio_) {
      audio_->pause(true);
      audio_->flush();
    }
  }
  {
    std::lock_guard<std::mutex> l(sub_m_);
    if (subs_)
      subs_->flush();
    ext_seek_us_ = seek_target_us_;
    if (ext_active_)
      ext_active_->seek(seek_target_us_);
  }
  last_frame_pts_ = kNoPts;
  audio_start_us_ = seek_target_us_;
  settling_ = true;
  if (sm_.state() == State::Buffering) {
    buffering_since_ = mono_us();
    emit_state();
  } else {
    enter_state(State::Buffering);
  }
  emit_position();
}

void Player::do_seek(int64_t position_ms)
{
  State s = sm_.state();
  if (s != State::Buffering && s != State::Playing && s != State::Paused && s != State::Ended)
    return;
  if (!demux_.is_open())
    return;  // ended after probe_only
  park_demux(true);
  reposition_parked(position_ms);
  unpark_demux();
}

void Player::do_set_audio(int index)
{
  if (!demux_.is_open())
    return;
  const TrackInfo *t = track(index);
  if (!t || t->type != AVMEDIA_TYPE_AUDIO) {
    emit_error(MAML_ERR_INVALID, "stream " + std::to_string(index) + " is not an audio stream", true);
    return;
  }
  if (index == audio_index_)
    return;
  int64_t pos_us = position_us();
  int64_t pos_ms = pos_us == kNoPts ? 0 : (pos_us - start_us_) / 1000;
  park_demux(true);
  close_audio();
  if (demux_.ensure_audio_profile(index) == MAML_ERR_STATE) {
    // Aborted by a stop that is queued behind this command.
    unpark_demux();
    return;
  }
  tracks_ = demux_.tracks();
  audio_index_ = index;
  audio_format_ = demux_.format(index);
  audio_open_format_ = audio_format_.get();
  demux_.select(index, demux_sub());
  if (open_audio_stream(index) != kOk) {
    audio_index_ = -1;
    demux_.select(-1, demux_sub());
  }
  // The demuxer read ahead of the picture; packets of the new track start
  // only from the read position, so the whole player re-seeks to the
  // current position (as Kodi does on an audio stream change).
  reposition_parked(pos_ms);
  unpark_demux();
  emit_tracks();
}

void Player::do_set_subtitle(int index)
{
  if (!demux_.is_open())
    return;
  if (index >= 0 && !(is_external(index) && ext_subs_[static_cast<size_t>(index - ext_base_)]->loaded())) {
    const TrackInfo *t = track(index);
    if (!t || t->type != AVMEDIA_TYPE_SUBTITLE) {
      emit_error(MAML_ERR_INVALID, "stream " + std::to_string(index) + " is not a subtitle stream", true);
      return;
    }
  }
  if (index == sub_index_)
    return;
  // Turning subtitles off needs no seek. Turning a track on re-seeks to
  // the current position, as an audio switch does: the demuxer has read up
  // to max_ahead_ms past the picture, and the new track's cues for that
  // stretch would otherwise never arrive.
  int old = sub_index_;
  int64_t pos_us = position_us();
  int64_t pos_ms = pos_us == kNoPts ? 0 : std::max<int64_t>(0, to_title_ms(pos_us));
  // An external track needs no re-seek: its cues come from memory.
  bool reseek = index >= 0 && !is_external(index) && sm_.state() != State::Ended;
  park_demux(reseek);
  close_subtitle();
  sq_.flush();
  sub_index_ = index;
  if (index >= 0 && open_subtitle(index) != kOk)
    sub_index_ = -1;
  demux_.select(demux_.selected_audio(), demux_sub());
  if (reseek && sub_index_ >= 0)
    reposition_parked(pos_ms);
  // Clear whatever the old track showed.
  if (old >= 0)
    emit_event(JsonObject()
                 .add("type", "subtitle_bitmap")
                 .add("stream", old)
                 .add("start_ms", static_cast<int64_t>(-1))
                 .add("end_ms", static_cast<int64_t>(-1))
                 .add("x", 0).add("y", 0).add("width", 0).add("height", 0)
                 .add("canvas_width", 0).add("canvas_height", 0)
                 .add("part", 0).add("parts", 0)
                 .add("buffer", static_cast<int64_t>(0))
                 .str());
  unpark_demux();
  emit_tracks();
}

bool Player::preroll_done()
{
  if (demux_eof_)
    return true;
  int64_t need = static_cast<int64_t>(opts_.preroll_ms) * 1000;
  size_t max_bytes = static_cast<size_t>(opts_.max_queue_mb) * 1024 * 1024;
  if (vq_.bytes() + aq_.bytes() >= max_bytes * 9 / 10)
    return true;
  bool v_ok = true, a_ok = true;
  {
    if (video_index_ >= 0) {
      int64_t held = vq_.duration_us();
      std::lock_guard<PriorityMutex> l(video_m_);
      if (video_)
        held += video_->stats().buffered_us;
      v_ok = held >= need;
    }
  }
  if (audio_index_ >= 0 && !audio_muted_) {
    int64_t held = aq_.duration_us();
    std::lock_guard<PriorityMutex> l(audio_m_);
    if (audio_)
      held += audio_->delay_us();
    a_ok = held >= need / 2;
  }
  // A title whose audio track ends early (or is sparse) must not hold
  // buffering forever: after 10 s the video alone decides.
  if (v_ok && !a_ok && mono_us() - buffering_since_ > 10000000)
    a_ok = true;
  return v_ok && a_ok;
}

// The TV can leave HDMI in the middle of a title (its Home key, another
// input, the receiver switching). The kernel then turns the output off: no
// frame is shown, the decoder stalls and the sound has nowhere to go. So the
// title is held where it is, and goes on from there when the display is back:
// the mode is set again, HDMI settles, and a seek to the same position makes
// the decoder and the Dolby Vision path start afresh. What the user asked for
// in between (pause, play) decides whether it then plays.
void Player::check_display(int64_t now)
{
  State s = sm_.state();
  if (!display_ || (s != State::Buffering && s != State::Playing && s != State::Paused))
    return;
  if (now - last_display_poll_ < kDisplayPollUs)
    return;
  last_display_poll_ = now;
  bool present = display_->sink_present();
  if (!display_lost_) {
    display_lost_polls_ = present ? 0 : display_lost_polls_ + 1;
    if (display_lost_polls_ < 2)  // a single low reading is a glitch
      return;
    MAML_LOGW(TAG, "no display on HDMI: holding the title");
    display_lost_ = true;
    display_back_at_ = display_ready_at_ = 0;
    update_output("display_present", "false");
    if (s == State::Playing) {
      pause_outputs(true);
      enter_state(State::Paused, "display-lost");
      emit_position();
    }
    return;
  }
  if (!present) {
    display_back_at_ = display_ready_at_ = 0;
    return;
  }
  if (!display_back_at_)
    display_back_at_ = now;
  if (!display_ready_at_) {
    int r = display_->reapply_mode();
    if (r != kOk && now - display_back_at_ < kDisplayBackUs)
      return;  // the EDID is still being read
    if (r != kOk)
      emit_error(MAML_ERR_DEVICE, "the display is back but its mode could not be set again", true);
    display_ready_at_ = now + static_cast<int64_t>(display_->settle_ms()) * 1000;
    return;
  }
  if (now < display_ready_at_)
    return;
  MAML_LOGI(TAG, "the display is back: continuing");
  display_lost_ = false;
  display_lost_polls_ = 0;
  update_output("display_present", "true");
  int64_t pos_us = position_us();
  do_seek(pos_us == kNoPts ? 0 : std::max<int64_t>(0, to_title_ms(pos_us)));
}

void Player::tick()
{
  State s = sm_.state();
  int64_t now = mono_us();
  if (kept_display_ && now >= kept_until_)
    release_kept_display();
  check_display(now);
  s = sm_.state();
  if (s == State::Buffering && preroll_done()) {
    State target = display_lost_ ? State::Paused : sm_.resume_target();
    if (target == State::Playing)
      pause_outputs(false);
    enter_state(target);
    emit_position();
  } else if (s == State::Playing) {
    bool ended = demux_eof_ && vq_.empty() && aq_.empty();
    if (ended && video_index_ >= 0) {
      std::lock_guard<PriorityMutex> l(video_m_);
      ended = !video_ || video_->drained();
    }
    if (ended && audio_index_ >= 0 && !audio_muted_) {
      std::lock_guard<PriorityMutex> l(audio_m_);
      ended = !audio_ || audio_->drained();
    }
    if (ended) {
      emit_position();
      pause_outputs(true);
      enter_state(State::Ended, "eof");
    } else if (!demux_eof_ && video_index_ >= 0 && vq_.empty()) {
      int64_t held = 0;
      {
        std::lock_guard<PriorityMutex> l(video_m_);
        if (video_)
          held = video_->stats().buffered_us;
      }
      if (held < kUnderrunUs) {
        MAML_LOGW(TAG, "underrun: video queue empty, %lld us held by the decoder", static_cast<long long>(held));
        pause_outputs(true);
        enter_state(State::Buffering, "underrun");
      }
    }
    if (sm_.state() == State::Playing && now - last_position_emit_ >= kPositionPeriodUs)
      emit_position();
  }
  if (sync_ && now - last_sync_poll_ >= 1000000 && (s == State::Playing || s == State::Paused)) {
    last_sync_poll_ = now;
    SyncStats st = sync_->stats();
    update_output("frames_released", std::to_string(st.frames_released));
    update_output("frames_dropped", std::to_string(st.frames_dropped));
    update_output("frames_skipped", std::to_string(st.frames_skipped));
    update_output("frames_late", std::to_string(st.frames_late));
    update_output("reanchors", std::to_string(st.reanchors));
    JsonObject drift;
    drift.add("v", st.av_drift_ms);
    std::string d = drift.str();
    update_output("av_drift_ms", d.substr(5, d.size() - 6));
  }
  emit_output_if_due(false);
  if (s != State::Idle)
    refresh_snapshot();
}

// ---------------------------------------------------------------- threads

void Player::start_threads()
{
  vq_.reset_abort();
  aq_.reset_abort();
  sq_.reset_abort();
  video_eos_serial_ = audio_eos_serial_ = -1;
  {
    std::lock_guard<std::mutex> l(demux_m_);
    park_req_ = false;
    parked_ = false;
  }
  running_ = true;
  demux_thread_ = std::thread([this] { demux_loop(); });
  video_thread_ = std::thread([this] { video_feed_loop(); });
  audio_thread_ = std::thread([this] { audio_feed_loop(); });
  sub_thread_ = std::thread([this] { subtitle_feed_loop(); });
}

void Player::stop_threads()
{
  running_ = false;
  demux_.set_abort(true);
  vq_.abort();
  aq_.abort();
  sq_.abort();
  demux_cv_.notify_all();
  for (std::thread *t : {&demux_thread_, &video_thread_, &audio_thread_, &sub_thread_})
    if (t->joinable())
      t->join();
}

void Player::park_demux(bool interrupt)
{
  if (!demux_thread_.joinable())
    return;
  std::unique_lock<std::mutex> l(demux_m_);
  park_req_ = true;
  if (interrupt)
    demux_.set_abort(true);
  demux_cv_.notify_all();
  demux_cv_.wait(l, [&] { return parked_ || !running_; });
  // The abort only had to get the thread out of a blocking read. Parked, it
  // reads nothing, and the control thread's own demux calls (probe, seek)
  // must not see it. A stop sets it again in stop_threads.
  if (interrupt)
    demux_.set_abort(false);
}

void Player::unpark_demux()
{
  demux_.set_abort(false);
  {
    std::lock_guard<std::mutex> l(demux_m_);
    park_req_ = false;
  }
  demux_cv_.notify_all();
}

bool Player::queues_full()
{
  size_t max_bytes = static_cast<size_t>(opts_.max_queue_mb) * 1024 * 1024;
  if (vq_.bytes() + aq_.bytes() + sq_.bytes() >= max_bytes)
    return true;
  int64_t ahead = static_cast<int64_t>(opts_.max_ahead_ms) * 1000;
  bool v_full = video_index_ < 0 || vq_.duration_us() >= ahead;
  bool a_full = audio_index_ < 0 || aq_.duration_us() >= ahead;
  return v_full && a_full;
}

void Player::demux_loop()
{
  pthread_setname_np(pthread_self(), "maml-demux");
  int errors = 0;
  while (running_) {
    {
      std::unique_lock<std::mutex> l(demux_m_);
      if (park_req_) {
        parked_ = true;
        demux_cv_.notify_all();
        demux_cv_.wait(l, [&] { return !park_req_ || !running_; });
        parked_ = false;
        continue;
      }
      if (demux_eof_ || queues_full()) {
        demux_cv_.wait_for(l, std::chrono::milliseconds(20));
        continue;
      }
    }
    Packet p;
    int r = demux_.read(p);
    if (r == 0) {
      errors = 0;
      // By what the demuxer selected: it lets a new live source replace a
      // stream, and the modules follow when its packets are due. Otherwise the
      // selection changes only while this thread is parked.
      if (p.stream_index == demux_.video_index())
        vq_.push(std::move(p));
      else if (p.stream_index == demux_.selected_audio())
        aq_.push(std::move(p));
      else if (p.stream_index == demux_.selected_subtitle())
        sq_.push(std::move(p));
      else
        av_packet_free(&p.pkt);
    } else if (r == AVERROR_EOF) {
      MAML_LOGI(TAG, "demux: end of file");
      demux_eof_ = true;
      vq_.set_eof();
      aq_.set_eof();
      sq_.set_eof();
    } else if (r == AVERROR_EXIT) {
      continue;  // interrupted for a park or a stop
    } else {
      char b[AV_ERROR_MAX_STRING_SIZE] = {0};
      av_strerror(r, b, sizeof(b));
      MAML_LOGW(TAG, "demux: read error %s", b);
      // libavformat already reconnected (http reconnect options); a few
      // more tries, then play out what is queued and report.
      if (++errors >= 5) {
        on_error(MAML_ERR_IO, std::string("read error: ") + b, true);
        demux_eof_ = true;
        vq_.set_eof();
        aq_.set_eof();
        sq_.set_eof();
      } else {
        std::unique_lock<std::mutex> l(demux_m_);
        demux_cv_.wait_for(l, std::chrono::milliseconds(200));
      }
    }
  }
  std::lock_guard<std::mutex> l(demux_m_);
  parked_ = true;
  demux_cv_.notify_all();
}

bool Player::follow_format(const Packet &p, PacketQueue &q, std::atomic<const StreamFormat *> &open_format, bool video)
{
  if (p.format.get() == open_format)
    return true;
  // What the old source still has in its module plays out first. The clock
  // tells when: the new packets go on in the same time.
  if (video) {
    FeederLock l(video_m_);
    if (video_)
      video_->feed_eos();
  }
  int64_t late = 0;
  while (running_ && p.serial == q.serial()) {
    int64_t clock = sync_->clock_us();
    if (p.pts_us == kNoPts || (clock != kNoPts && clock >= p.pts_us))
      break;
    // In case the clock stops just before that, with nothing left to play.
    if (api_state_ == static_cast<int>(State::Playing) && clock != kNoPts && clock + kNewSourceLateUs >= p.pts_us) {
      if (!late)
        late = mono_us() + 2 * kNewSourceLateUs;
      else if (mono_us() > late)
        break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  post([this, f = p.format, serial = p.serial, start = p.pts_us, video] { do_open_format(f, serial, start, video); });
  while (running_ && p.serial == q.serial() && p.format.get() != open_format)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  return running_ && p.serial == q.serial();
}

void Player::do_open_format(std::shared_ptr<const StreamFormat> f, int serial, int64_t start_us, bool video)
{
  // The queue was flushed or the title stopped in the meantime: the next
  // packet asks again.
  if (!f || !running_ || serial != (video ? vq_ : aq_).serial())
    return;
  tracks_ = f->tracks;
  if (!video) {
    close_audio();
    audio_index_ = f->index;
    audio_format_ = f;
    if (open_audio(f->index, f->codecpar, f->time_base) != kOk)
      audio_index_ = -1;
    else if (sm_.state() == State::Playing) {
      std::lock_guard<PriorityMutex> l(audio_m_);
      audio_->pause(false);
    }
    audio_open_format_ = f.get();
    emit_tracks();
    return;
  }
  // Everything holds while the decoder and perhaps the display mode change,
  // as at the start of a title.
  if (sm_.state() == State::Playing) {
    pause_outputs(true);
    enter_state(State::Buffering, "source-changed");
  }
  {
    std::lock_guard<PriorityMutex> l(video_m_);
    if (video_) {
      video_->close();
      video_.reset();
    }
  }
  video_index_ = f->index;
  video_format_ = f;
  emit_tracks();
  set_video_info(f->video);
  int r = open_video(f->codecpar, f->time_base, start_us);
  video_open_format_ = f.get();
  if (r != kOk)
    do_fatal(r, "video output open failed for the new source");
}

void Player::video_feed_loop()
{
  pthread_setname_np(pthread_self(), "maml-vfeed");
  while (running_) {
    Packet p;
    if (!vq_.pop(p, 50)) {
      if (vq_.eof() && vq_.empty()) {
        FeederLock l(video_m_);
        int serial = vq_.serial();
        if (video_ && video_eos_serial_ != serial && vq_.eof()) {
          video_->feed_eos();
          video_eos_serial_ = serial;
        }
      }
      continue;
    }
    bool ready = follow_format(p, vq_, video_open_format_, true);
    while (running_ && ready) {
      int r;
      {
        FeederLock l(video_m_);
        if (!video_ || p.serial != vq_.serial())
          break;
        r = video_->feed(p, kFeedTimeoutMs);
      }
      if (r == kErrAgain) {
        // Out of the lock for a moment: std::mutex is not fair, and the
        // control thread waits for this lock to pause, flush or close.
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        continue;
      }
      if (r != kOk)
        MAML_LOGD(TAG, "video feed: %s", error_name(r));
      break;
    }
    av_packet_free(&p.pkt);
  }
}

void Player::audio_feed_loop()
{
  pthread_setname_np(pthread_self(), "maml-afeed");
  while (running_) {
    Packet p;
    if (!aq_.pop(p, 50)) {
      if (aq_.eof() && aq_.empty()) {
        FeederLock l(audio_m_);
        int serial = aq_.serial();
        if (audio_ && audio_eos_serial_ != serial && aq_.eof()) {
          audio_->write_eos();
          audio_eos_serial_ = serial;
        }
      }
      continue;
    }
    // The demuxer starts at the key frame before the target; audio that
    // ends before the target is not played (Kodi drops it the same way
    // after an accurate seek). The video side drops its early frames in
    // AvSync (frames before AvSync::reset's start_pts_us).
    int64_t start = audio_start_us_.load();
    if (start != kNoPts && p.pts_us != kNoPts && p.pts_us + std::max<int64_t>(p.duration_us, 1) <= start) {
      av_packet_free(&p.pkt);
      continue;
    }
    bool ready = audio_muted_ || follow_format(p, aq_, audio_open_format_, false);
    while (running_ && ready && !audio_muted_) {
      int r;
      {
        FeederLock l(audio_m_);
        if (!audio_ || p.serial != aq_.serial())
          break;
        r = audio_->write(p, kFeedTimeoutMs);
      }
      if (r == kErrAgain) {
        // Out of the lock for a moment: std::mutex is not fair, and the
        // control thread waits for this lock to pause, flush or close.
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        continue;
      }
      if (r != kOk)
        MAML_LOGD(TAG, "audio write: %s", error_name(r));
      break;
    }
    av_packet_free(&p.pkt);
  }
}

void Player::subtitle_feed_loop()
{
  pthread_setname_np(pthread_self(), "maml-sfeed");
  std::vector<SubtitleCue> cues;
  while (running_) {
    // External track: hand on the cues up to max_ahead_ms past the
    // position, as the demuxer reads embedded tracks ahead.
    {
      std::unique_lock<std::mutex> l(sub_m_);
      if (ext_active_) {
        // The clock as position_us() reads it, never behind the last target
        // (position_us() itself belongs to the control thread).
        int64_t pos = sync_ ? sync_->clock_us() : kNoPts;
        if (pos == kNoPts)
          pos = last_frame_pts_.load();
        if (pos == kNoPts || pos < ext_seek_us_)
          pos = ext_seek_us_;
        {
          int stream = ext_stream_;
          cues.clear();
          ext_active_->pump(pos + static_cast<int64_t>(opts_.max_ahead_ms) * 1000, cues);
          l.unlock();
          if (!cues.empty())
            emit_subtitle_cues(stream, cues);
          cues.clear();
        }
      }
    }
    Packet p;
    if (!sq_.pop(p, 50))
      continue;
    int stream = p.stream_index;
    {
      std::lock_guard<std::mutex> l(sub_m_);
      if (subs_ && p.serial == sq_.serial()) {
        cues.clear();
        int r = subs_->decode(p, cues);
        if (r != kOk)
          MAML_LOGD(TAG, "subtitle decode: %s", error_name(r));
      }
    }
    av_packet_free(&p.pkt);
    if (!cues.empty())
      emit_subtitle_cues(stream, cues);
    cues.clear();
  }
}

// ---------------------------------------------------------------- events

int64_t Player::to_title_ms(int64_t media_us) const
{
  if (media_us == kNoPts)
    return -1;
  return (media_us - start_us_) / 1000;
}

int64_t Player::position_us()
{
  int64_t pos = sync_ ? sync_->clock_us() : kNoPts;
  if (pos == kNoPts)
    pos = last_frame_pts_.load();
  if (pos == kNoPts)
    pos = seek_target_us_;
  // After an open or seek the clock may start a little before the target
  // (the audio packet that straddles it); the position never goes back
  // behind the target the user asked for.
  if (settling_.load() && seek_target_us_ != kNoPts) {
    if (pos < seek_target_us_)
      return seek_target_us_;
    settling_ = false;
  }
  return pos;
}

void Player::emit_state(const char *reason)
{
  JsonObject o;
  o.add("type", "state").add("state", state_name(sm_.state()));
  if (reason)
    o.add("reason", reason);
  emit_event(o.str());
}

void Player::emit_position()
{
  last_position_emit_ = mono_us();
  int64_t pos = position_us();
  int64_t ms = pos == kNoPts ? 0 : std::max<int64_t>(0, to_title_ms(pos));
  if (duration_ms_ > 0)
    ms = std::min(ms, duration_ms_);
  int64_t ahead = std::max(vq_.last_pts_us(), aq_.last_pts_us());
  int64_t buffered = ahead == kNoPts ? ms : std::max(ms, to_title_ms(ahead));
  emit_event(JsonObject().add("type", "position").add("ms", ms).add("buffered_ms", buffered).str());
}

static std::string track_json(const TrackInfo &t)
{
  JsonObject o;
  o.add("index", t.index).add("codec", t.codec).add("profile", t.profile).add("language", t.language);
  o.add("title", t.title);
  if (t.type == AVMEDIA_TYPE_AUDIO)
    o.add("channels", t.channels).add("channel_layout", t.channel_layout).add("sample_rate", t.sample_rate);
  if (t.type == AVMEDIA_TYPE_VIDEO || t.type == AVMEDIA_TYPE_SUBTITLE)
    o.add("width", t.width).add("height", t.height);
  if (t.type == AVMEDIA_TYPE_SUBTITLE)
    o.add("bitmap", t.bitmap);
  o.add("default", t.is_default).add("forced", t.forced).add("hearing_impaired", t.hearing_impaired);
  o.add("visual_impaired", t.visual_impaired).add("commentary", t.commentary).add("original", t.original);
  o.add("dub", t.dub);
  return o.str();
}

void Player::emit_tracks()
{
  JsonArray v, a, s;
  for (const TrackInfo &t : tracks_) {
    if (t.type == AVMEDIA_TYPE_VIDEO)
      v.add_raw(track_json(t));
    else if (t.type == AVMEDIA_TYPE_AUDIO)
      a.add_raw(track_json(t));
    else if (t.type == AVMEDIA_TYPE_SUBTITLE)
      s.add_raw(track_json(t));
  }
  for (size_t i = 0; i < ext_subs_.size(); i++) {
    if (!ext_subs_[i]->loaded())
      continue;
    TrackInfo t = ext_subs_[i]->info(ext_base_ + static_cast<int>(i));
    JsonObject o;
    o.add("index", t.index).add("codec", t.codec).add("language", t.language).add("title", t.title);
    o.add("bitmap", t.bitmap).add("default", t.is_default).add("forced", t.forced);
    o.add("hearing_impaired", t.hearing_impaired).add("external", true);
    s.add_raw(o.str());
  }
  JsonObject sel;
  sel.add("video", video_index_.load()).add("audio", audio_index_.load()).add("subtitle", sub_index_.load());
  emit_event(JsonObject()
                 .add("type", "tracks")
                 .add_raw("video", v.str())
                 .add_raw("audio", a.str())
                 .add_raw("subtitle", s.str())
                 .add_raw("selected", sel.str())
                 .str());
}

static std::string video_json(const VideoInfo &v)
{
  JsonObject o;
  o.add("type", "video").add("stream", v.stream_index).add("codec", v.codec).add("profile", v.profile);
  o.add("width", v.width).add("height", v.height).add("bit_depth", v.bit_depth);
  o.add("frame_rate", v.frame_rate.den ? av_q2d(v.frame_rate) : 0.0);
  o.add("frame_rate_num", v.frame_rate.num).add("frame_rate_den", v.frame_rate.den);
  o.add("dv_profile", v.dv.profile).add("dv_level", v.dv.level).add("rpu_present", v.dv.rpu_present);
  o.add("el_present", v.dv.el_present).add("bl_compat_id", v.dv.bl_compat_id);
  o.add("fel", v.fel).add("fel_source", v.fel_source);
  o.add("hdr_type", hdr_type_name(v.hdr)).add("color_trc", v.color_trc).add("color_primaries", v.color_primaries);
  return o.str();
}

void Player::emit_video()
{
  emit_event(video_json(video_info_));
}

void Player::emit_output_if_due(bool force)
{
  std::string json;
  {
    std::lock_guard<std::mutex> l(out_m_);
    int64_t now = mono_us();
    if (!output_dirty_ || (!force && now - last_output_emit_ < kOutputPeriodUs))
      return;
    JsonObject o;
    o.add("type", "output");
    for (const auto &kv : output_)
      o.add_raw(kv.first.c_str(), kv.second);
    json = o.str();
    output_dirty_ = false;
    last_output_emit_ = now;
  }
  emit_event(json);
}

void Player::emit_subtitle_cues(int stream, std::vector<SubtitleCue> &cues)
{
  for (SubtitleCue &c : cues) {
    int64_t start = to_title_ms(c.start_us);
    int64_t end = to_title_ms(c.end_us);
    if (c.kind == SubtitleCue::Kind::Text || c.kind == SubtitleCue::Kind::Ass) {
      emit_event(JsonObject()
                     .add("type", "subtitle_text")
                     .add("stream", stream)
                     .add("start_ms", start)
                     .add("end_ms", end)
                     .add("text", c.text)
                     .add("ass", c.kind == SubtitleCue::Kind::Ass)
                     .str());
      continue;
    }
    if (c.kind == SubtitleCue::Kind::Clear || c.rects.empty()) {
      emit_event(JsonObject()
                     .add("type", "subtitle_bitmap")
                     .add("stream", stream)
                     .add("start_ms", start)
                     .add("end_ms", end)
                     .add("x", 0).add("y", 0).add("width", 0).add("height", 0)
                     .add("canvas_width", c.canvas_width).add("canvas_height", c.canvas_height)
                     .add("part", 0).add("parts", 0)
                     .add("buffer", static_cast<int64_t>(0))
                     .str());
      continue;
    }
    int parts = static_cast<int>(c.rects.size());
    for (int i = 0; i < parts; i++) {
      SubtitleCue::Rect &r = c.rects[static_cast<size_t>(i)];
      size_t row = static_cast<size_t>(r.width) * 4;
      if (r.width <= 0 || r.height <= 0 || r.stride < static_cast<int>(row) ||
          r.rgba.size() < static_cast<size_t>(r.stride) * static_cast<size_t>(r.height - 1) + row)
        continue;
      auto *buf = static_cast<maml_rgba_buffer *>(malloc(sizeof(maml_rgba_buffer) + row * static_cast<size_t>(r.height)));
      if (!buf)
        continue;
      buf->width = r.width;
      buf->height = r.height;
      buf->stride = static_cast<int32_t>(row);
      buf->reserved = 0;
      for (int y = 0; y < r.height; y++)
        memcpy(buf->data + row * static_cast<size_t>(y), r.rgba.data() + static_cast<size_t>(r.stride) * static_cast<size_t>(y), row);
      events_.post(JsonObject()
                       .add("type", "subtitle_bitmap")
                       .add("stream", stream)
                       .add("start_ms", start)
                       .add("end_ms", end)
                       .add("x", r.x).add("y", r.y).add("width", r.width).add("height", r.height)
                       .add("canvas_width", c.canvas_width).add("canvas_height", c.canvas_height)
                       .add("part", i).add("parts", parts)
                       .add("forced", r.forced)
                       .add("buffer", static_cast<int64_t>(reinterpret_cast<uintptr_t>(buf)))
                       .str(),
                   buf);
    }
  }
}

void Player::emit_error(int code, const std::string &message, bool recoverable)
{
  MAML_LOGE(TAG, "error %s (%d): %s%s", error_name(code), code, message.c_str(), recoverable ? " (recoverable)" : "");
  emit_event(JsonObject()
                 .add("type", "error")
                 .add("code", code)
                 .add("name", error_name(code))
                 .add("message", redact_text(message))
                 .add("recoverable", recoverable)
                 .str());
}

void Player::refresh_snapshot()
{
  JsonObject o;
  o.add("state", state_name(sm_.state()));
  int64_t pos = sm_.state() == State::Idle ? kNoPts : position_us();
  o.add("position_ms", pos == kNoPts ? static_cast<int64_t>(0) : std::max<int64_t>(0, to_title_ms(pos)));
  o.add("duration_ms", duration_ms_);
  int64_t ahead = std::max(vq_.last_pts_us(), aq_.last_pts_us());
  o.add("buffered_ms", ahead == kNoPts ? static_cast<int64_t>(0) : std::max<int64_t>(0, to_title_ms(ahead)));
  o.add("url", redact_url(url_));
  o.add("video", video_index_.load()).add("audio", audio_index_.load()).add("subtitle", sub_index_.load());
  o.add("playing_wanted", sm_.want_play());
  o.add("speed", speed_).add("audio_delay_ms", static_cast<int64_t>(audio_delay_us_ / 1000));
  JsonArray rect;
  for (int v : rect_)
    rect.add_raw(std::to_string(v));
  o.add_raw("rect", rect_set_ ? rect.str() : "null");
  o.add_raw("video_info", have_video_info_ ? video_json(video_info_) : "null");
  {
    std::lock_guard<std::mutex> l(out_m_);
    JsonObject out;
    for (const auto &kv : output_)
      out.add_raw(kv.first.c_str(), kv.second);
    o.add_raw("output", out.str());
  }
  std::lock_guard<std::mutex> l(snap_m_);
  snapshot_ = o.str();
}

// ---------------------------------------------------------------- hooks

void Player::update_output(const std::string &key, const std::string &json_value)
{
  std::lock_guard<std::mutex> l(out_m_);
  auto it = output_.find(key);
  if (it != output_.end() && it->second == json_value)
    return;
  output_[key] = json_value;
  output_dirty_ = true;
}

void Player::update_video_info(const VideoInfo &info)
{
  post([this, info] {
    video_info_ = info;
    have_video_info_ = true;
    emit_video();
  });
}

void Player::on_video_frame(int64_t pts_us, int64_t, bool dropped)
{
  if (dropped)
    frames_dropped_++;
  else
    frames_shown_++;
  if (!dropped)
    last_frame_pts_ = pts_us;
}

void Player::on_error(int code, const std::string &message, bool recoverable)
{
  if (recoverable) {
    emit_error(code, message, true);
    return;
  }
  post([this, code, message] {
    if (sm_.state() != State::Idle && sm_.state() != State::Error)
      do_fatal(code, message);
  });
}

void Player::emit_event(const std::string &json)
{
  events_.post(json);
}

// ---------------------------------------------------------------- API

static State state_of(const std::atomic<int> &s)
{
  return static_cast<State>(s.load());
}

int Player::open(const char *url, const char *headers_json, int64_t start_ms, const char *options_json)
{
  if (!url || !*url || start_ms < 0)
    return MAML_ERR_INVALID;
  OpenRequest req;
  req.url = url;
  req.start_ms = start_ms;
  std::string err;
  if (!parse_headers(headers_json ? headers_json : "", req.headers, &err)) {
    MAML_LOGE(TAG, "headers_json: %s", err.c_str());
    return MAML_ERR_INVALID;
  }
  if (!parse_options(options_json ? options_json : "", req.options, &err)) {
    MAML_LOGE(TAG, "options_json: %s", err.c_str());
    return MAML_ERR_INVALID;
  }
  // A previous playback is stopped by do_open; abort its blocking reads now.
  if (state_of(api_state_) != State::Idle)
    demux_.set_abort(true);
  post([this, req] { do_open(req); });
  return MAML_OK;
}

int Player::play()
{
  if (!StateMachine::accepts(Command::Play, state_of(api_state_)))
    return MAML_ERR_STATE;
  post([this] { do_play(); });
  return MAML_OK;
}

int Player::pause()
{
  if (!StateMachine::accepts(Command::Pause, state_of(api_state_)))
    return MAML_ERR_STATE;
  post([this] { do_pause(); });
  return MAML_OK;
}

int Player::seek(int64_t position_ms)
{
  if (position_ms < 0)
    return MAML_ERR_INVALID;
  if (!StateMachine::accepts(Command::Seek, state_of(api_state_)))
    return MAML_ERR_STATE;
  post([this, position_ms] { do_seek(position_ms); });
  return MAML_OK;
}

int Player::stop()
{
  demux_.set_abort(true);  // a blocking open or read returns now
  post_sync([this] { do_stop(); });
  return MAML_OK;
}

int Player::set_audio_track(int stream_index)
{
  if (stream_index < 0)
    return MAML_ERR_INVALID;
  if (!StateMachine::accepts(Command::SetAudio, state_of(api_state_)))
    return MAML_ERR_STATE;
  post([this, stream_index] { do_set_audio(stream_index); });
  return MAML_OK;
}

int Player::set_subtitle_track(int stream_index)
{
  if (stream_index < -1)
    return MAML_ERR_INVALID;
  if (!StateMachine::accepts(Command::SetSubtitle, state_of(api_state_)))
    return MAML_ERR_STATE;
  post([this, stream_index] { do_set_subtitle(stream_index); });
  return MAML_OK;
}

int Player::set_video_rect(int x, int y, int w, int h)
{
  if (w < 0 || h < 0)
    return MAML_ERR_INVALID;
  post([this, x, y, w, h] {
    rect_set_ = true;
    rect_[0] = x;
    rect_[1] = y;
    rect_[2] = w;
    rect_[3] = h;
    std::lock_guard<PriorityMutex> l(video_m_);
    if (video_)
      video_->set_rect(x, y, w, h);
  });
  return MAML_OK;
}

int Player::set_ui_visible(bool visible)
{
  post([this, visible] {
    ui_visible_ = visible;
    std::lock_guard<PriorityMutex> l(video_m_);
    if (video_)
      video_->set_ui_visible(visible);
  });
  return MAML_OK;
}

int Player::set_speed(double speed)
{
  if (!(speed > 0.0 && speed <= 16.0))
    return MAML_ERR_INVALID;
  post([this, speed] {
    if (speed == speed_)
      return;
    int r = kOk;
    {
      std::lock_guard<PriorityMutex> l(video_m_);
      if (video_)
        r = video_->set_speed(speed);
    }
    if (r != kOk) {
      emit_error(r, "speed " + std::to_string(speed) + " not supported", true);
      return;
    }
    speed_ = speed;
    bool mute = speed != 1.0;
    if (mute != audio_muted_.load()) {
      // Passthrough cannot change speed: audio leaves the clock and its
      // packets are dropped; back at 1.0 a re-seek brings it back in sync.
      audio_muted_ = mute;
      if (sync_)
        sync_->set_audio(mute ? nullptr : audio_.get());
      if (mute) {
        std::lock_guard<PriorityMutex> l(audio_m_);
        if (audio_) {
          audio_->pause(true);
          audio_->flush();
        }
      }
    }
    if (sync_)
      sync_->set_speed(speed);
    if (!mute && audio_index_ >= 0 && sm_.state() != State::Idle) {
      int64_t pos = position_us();
      do_seek(pos == kNoPts ? 0 : std::max<int64_t>(0, to_title_ms(pos)));
    }
    refresh_snapshot();
  });
  return MAML_OK;
}

int Player::set_audio_delay_ms(int ms)
{
  if (ms < -10000 || ms > 10000)
    return MAML_ERR_INVALID;
  post([this, ms] {
    audio_delay_us_ = static_cast<int64_t>(ms) * 1000;
    if (sync_)
      sync_->set_audio_delay_us(audio_delay_us_);
    refresh_snapshot();
  });
  return MAML_OK;
}

std::string Player::state_json()
{
  std::lock_guard<std::mutex> l(snap_m_);
  return snapshot_;
}

}  // namespace maml
