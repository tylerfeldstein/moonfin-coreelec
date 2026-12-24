// SPDX-License-Identifier: GPL-2.0-or-later
//
// VideoOut (src/internal/video_out.h) on the Amlogic decoder: libamcodec in
// ES mode, the Dolby Vision and HDR controls on the CRTC, frames dequeued
// from /dev/video10 and handed back at the time AvSync gives.
//
// Ported from an earlier test program (Profile 7 FEL, HDR10 and P8.1 proven on
// the box) and CoreELEC Kodi aml-5.15.196-22.0 @ 7f0e2c6a,
// xbmc/cores/VideoPlayer/DVDCodecs/Video/AMLCodec.cpp: OpenDecoder
// (:2208-2629), AddData (:2891-3039), DequeueBuffer/GetPicture/ReleaseFrame
// (:3250-3438), Reset (:2832-2889), CloseDecoder (:2730-2812). Copyright (C)
// 2005-2018 Team Kodi, https://kodi.tv, GPL-2.0-or-later. Line numbers and
// the order of every write: CoreELEC's Kodi, branch aml-5.15.196-22.0.
//
// This program is free software; you can redistribute it and/or modify it
// under the terms of the GNU General Public License as published by the Free
// Software Foundation; either version 2 of the License, or (at your option)
// any later version.
//
// Decisions beyond Kodi, each in a comment where it is made:
//   - The decoder opens at the first packet for a Profile 4/7 title with an
//     enhancement layer under dv "auto": FEL vs MEL comes from the first RPU,
//     and FEL changes the decoder mode, so it must be known before
//     codec_init (Kodi parses the RPU in its bitstream converter before
//     OpenDecoder for the same reason).
//   - The display mode is set at the first dequeued frame (the order proven
//    ). pause(false) before that frame waits for it, the mode set and
//     the HDMI settle, so audio does not start into a resyncing HDMI link.
//   - The header is written once at open and after every reset (Kodi).
//     MAML_HEADER_EVERY_PACKET=1 writes it before every packet, as a test
//     run of a test player did.
//
// Environment:
//   MAML_HEADER_EVERY_PACKET=1  see above.
//   MAML_START_FORCE_READY=0    pause(false) before the buffer gate opened
//                               does not open it (default 1: it does, so
//                               the first frame and the mode set come before
//                               audio starts).
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/defs.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mathematics.h>
}

#include "../display/drm_layer.h"
#include "aml_hw.h"
#include "av_sync.h"
#include "bitstream.h"
#include "display.h"
#include "dovi_rpu.h"
#include "hevc_sps.h"
#include "hw.h"
#include "json.h"
#include "log.h"
#include "video_out.h"

namespace maml {
namespace {

constexpr const char *TAG = "video";

// libamcodec and Kodi constants (vformat.h, codec_type.h, amstream.h,
// AMLCodec.cpp :354-407).
constexpr int kVfMpeg12 = 0, kVfH264 = 2, kVfVc1 = 6, kVfHevc = 11, kVfAv1 = 16;
constexpr int kDfUnknown = 0, kDfH264 = 4, kDfWmv3 = 10, kDfWvc1 = 11, kDfHevc = 15, kDfAv1 = 18;
constexpr int kModeSingle = 0, kModeFrame = 1, kModeStream = 2;
constexpr int kPathAmlvideoAmvideo = 1;
constexpr uintptr_t kExternalPts = 1;
constexpr unsigned kTrickmodeNone = 0;
constexpr unsigned kAvSyncThresh = 90000 * 30;
constexpr int kUnitFreq = 96000;
constexpr uint64_t kPtsBase = 100ull << 32;     // PTS_US64_BASE
constexpr int kRwWaitMs = 5;                     // RW_WAIT_TIME
constexpr uint64_t kDvLlDisable = 0;
constexpr uint64_t kDvFollowSource = 1;
constexpr uint64_t kDvForceOutput = 2;
constexpr uint64_t kDvModeBypass = 5;
constexpr uint64_t kNoVblank = UINT64_MAX;
constexpr int kHold = 4;           // frames held out of /dev/video10 at once
constexpr int kLazyMaxPackets = 24;  // packets read for an RPU before the header decides

constexpr const char *kDisableVideo = "/sys/class/video/disable_video";
constexpr const char *kTsync = "/sys/class/tsync/enable";
constexpr const char *kFreerun = "/sys/class/video/freerun_mode";
constexpr const char *kBlackout = "/sys/class/video/blackout_policy";
constexpr const char *kNalSkip = "/sys/module/amvdec_h265/parameters/nal_skip_policy";
constexpr const char *kPreDecode = "/sys/module/amvdec_h265/parameters/pre_decode_buf_level";
constexpr const char *kDecControl = "/sys/module/amvdec_h264/parameters/dec_control";
constexpr const char *kAv1FrontBack = "/sys/module/amvdec_av1_fb/parameters/front_back_mode";
// The controls over a Dolby Vision title. The TV maps the whole picture by each
// scene's metadata, so in a dark scene it dims the controls too. With graphics
// priority the core writes metadata that keeps the UI at its own brightness
// (amdv_graphic_max, nits), at the price of a film picture 5 to 8 % darker. So
// it is on only while the UI shows controls (measured on the box).
// The second value also makes the core look again while the title is paused.
// From a queued picture, or a sysfs write, to the kernel having used it: two
// vsyncs at 24 Hz, with margin.
constexpr int64_t kUiSettleUs = 150000;
constexpr const char *kDvPriority = "/sys/class/amdolby_vision/force_priority";
constexpr const char *kDvGraphicMax = "/sys/module/aml_media/parameters/amdv_graphic_max";
constexpr const char *kDvGraphicNits = "400";
constexpr const char *kVfmMap = "/sys/class/vfm/map";

const char *const kCrtcProps[] = {"dv_enable", "dv_ll_policy", "dv_policy", "dv_mode",
                                   "enable_hdr10plus", "hdr_policy", "force_output"};

bool env_flag(const char *name, bool dflt)
{
  const char *e = getenv(name);
  if (!e || !*e)
    return dflt;
  return strcmp(e, "0") != 0;
}

// The first integer of a sysfs value ("1: enabled" is 1), or the text.
std::string norm(const std::string &v)
{
  char *end = nullptr;
  long n = strtol(v.c_str(), &end, 0);
  if (end && end != v.c_str())
    return std::to_string(n);
  return v;
}

// Saves each sysfs value before the first write and, at the end, writes back
// only the values that differ (no write for a value that is already right,
// so the record shows what really changed).
class Saved {
 public:
  int write(const std::string &path, const std::string &value)
  {
    bool have = false;
    for (auto &s : saved_)
      have = have || s.first == path;
    if (!have) {
      std::string old;
      if (hw::read_text(path, &old))
        saved_.emplace_back(path, old);
    }
    return hw::write_text(path, value);
  }
  void restore()
  {
    for (auto it = saved_.rbegin(); it != saved_.rend(); ++it) {
      if (it->first == kVfmMap)
        continue;  // restored by its own commands
      std::string now;
      if (hw::read_text(it->first, &now) && norm(now) == norm(it->second))
        continue;
      hw::write_text(it->first, it->second);
    }
    saved_.clear();
  }

 private:
  std::vector<std::pair<std::string, std::string>> saved_;
};

enum class Codec { None, Hevc, H264, Av1, Mpeg2, Vc1Adv, Vc1Simple };

const char *codec_name(Codec c)
{
  switch (c) {
  case Codec::Hevc: return "HEVC";
  case Codec::H264: return "H264";
  case Codec::Av1: return "AV1";
  case Codec::Mpeg2: return "MPEG2";
  case Codec::Vc1Adv: return "VC1 (WVC1)";
  case Codec::Vc1Simple: return "VC1 (WMV3)";
  default: return "none";
  }
}

struct Unit {
  Bytes data;
  size_t off = 0;
  int64_t pts_us = kNoPts;
  bool checked_in = false;
  bool header = false;  // the stream header (no pts)
  Bytes hdr10p;         // HDR10+ T.35 payload to check in with the packet
};

struct Held {
  uint32_t index;
  int64_t pts_us;
};

class AmlVideoOut final : public VideoOut {
 public:
  ~AmlVideoOut() override { close(); }

  int open(const VideoParams &params, const ModuleContext &ctx) override
  {
    std::unique_lock<std::mutex> l(m_);
    ctx_ = ctx;
    vp_ = params;
    info_ = params.info;
    cp_ = params.codecpar;
    if (!cp_)
      return MAML_ERR_INVALID;
    header_every_packet_ = env_flag("MAML_HEADER_EVERY_PACKET", false);
    force_ready_on_start_ = env_flag("MAML_START_FORCE_READY", true);
    if (hw::fake()) {
      // Module parameters the fake sysfs tree does not seed (the box has
      // them; values unknown from measurements on the box, not checked).
      hw::fake_seed(kDecControl, "0");
      hw::fake_seed(kBlackout, "1");
      hw::fake_seed(kAv1FrontBack, "1");
    }

    double fps = info_.frame_rate.num > 0 && info_.frame_rate.den > 0 ? av_q2d(info_.frame_rate) : 0;
    frame_dur_us_ = fps > 1 ? static_cast<int64_t>(std::llround(1e6 / fps)) : 41708;

    int r = choose_codec();
    if (r != kOk)
      return r;
    r = make_header();
    if (r != kOk)
      return r;

    drm_ = DrmLayer::create(ctx.drm_fd);
    if (drm_ && !drm_->ok())
      drm_.reset();
    if (drm_) {
      hdr_cap_ = drm_->get_long(DrmObj::Connector, "hdr_cap");
      dv_cap_ = drm_->get_long(DrmObj::Connector, "dv_cap");
      for (size_t i = 0; i < sizeof(kCrtcProps) / sizeof(kCrtcProps[0]); i++)
        crtc_saved_[i] = drm_->get_long(DrmObj::Crtc, kCrtcProps[i]);
      if (crtc_saved_[0] == 1)
        crtc_saved_[0] = 0;  // dv_enable: only left on by a close without a display
    }
    sink_hdr10plus_ = hdr_cap_ > 0 && (hdr_cap_ & 1);

    decide_dv();
    if (ctx_.display)
      ctx_.display->set_source_aspect(cp_->width, cp_->height, cp_->sample_aspect_ratio);

    paused_ = true;
    stop_ = false;
    serial_start_pts_ = params.start_pts_us;
    if (!lazy_) {
      r = open_decoder_locked(l);
      if (r != kOk)
        return r;
    } else {
      MAML_LOGI(TAG, "Dolby Vision profile %d with an enhancement layer, dv auto: the first RPU decides FEL or MEL",
                info_.dv.profile);
    }
    pacer_ = std::thread([this] { pace_loop(); });
    return kOk;
  }

  int feed(const Packet &p, int timeout_ms) override
  {
    int64_t deadline = mono_us() + static_cast<int64_t>(timeout_ms) * 1000;
    std::unique_lock<std::mutex> l(m_);
    if (failed_)
      return MAML_ERR_DEVICE;
    if (!again_) {
      int r = convert(p);
      if (r != kOk) {
        stats_.decoder_errors++;
        return r;
      }
      if (lazy_ && !decoder_open_) {
        lazy_packets_++;
        if (lazy_decided_ || lazy_packets_ >= kLazyMaxPackets) {
          if (!lazy_decided_)
            MAML_LOGW(TAG, "no RPU in the first %d packets: FEL/MEL from the configuration record", lazy_packets_);
          r = open_decoder_locked(l);
          if (r != kOk) {
            failed_ = true;
            if (ctx_.hooks)
              ctx_.hooks->on_error(r, "video decoder open failed", false);
            return r;
          }
        } else {
          return kOk;  // kept in the backlog until the decoder opens
        }
      }
    }
    int r = drain_backlog(l, deadline);
    again_ = r == kErrAgain;
    return r;
  }

  void feed_eos() override
  {
    std::unique_lock<std::mutex> l(m_);
    eos_ = true;
    if (lazy_ && !decoder_open_ && !backlog_.empty()) {
      if (open_decoder_locked(l) != kOk) {
        failed_ = true;
        return;
      }
      drain_backlog(l, mono_us() + 2000000);
    }
    // A clip shorter than the buffer gate would never open it: the decoder
    // gets everything there is (a test player ran into this on short clips).
    if (decoder_open_ && !level_ready_)
      set_ready_locked("end of stream");
    cv_.notify_all();
  }

  bool drained() override { return drained_.load(); }

  void flush(int64_t new_start_pts_us) override
  {
    std::unique_lock<std::mutex> l(m_);
    backlog_.erase(std::remove_if(backlog_.begin(), backlog_.end(), [](const Unit &u) { return !u.header; }),
                   backlog_.end());
    again_ = false;
    eos_ = false;
    drained_ = false;
    serial_start_pts_ = new_start_pts_us;
    max_fed_pts_ = first_fed_pts_ = kNoPts;
    last_released_pts_ = kNoPts;
    freerun_t0_ = 0;
    last_queued_vblank_ = kNoVblank;
    if (!decoder_open_)
      return;
    // A write for the controls that the kernel has not taken yet (next vsync)
    // must not meet the picture held over the reset, see apply_ui_locked.
    int64_t settled = ui_written_us_ + kUiSettleUs;
    while (ui_written_us_ && mono_us() < settled)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    // Kodi CAMLCodec::Reset (:2832-2889): the last picture stays on screen
    // (blackout_policy 0) while the decoder is reset.
    std::string blackout;
    bool have_blackout = hw::read_text(kBlackout, &blackout);
    if (have_blackout)
      sysfs_.write(kBlackout, "0");
    if (speed_ != 1.0)
      amc_->set_cntl_mode(kTrickmodeNone);
    amc_->pause();
    amc_->reset();
    // Frames held out of /dev/video10 are forgotten, not queued back: the
    // reset took them back.
    held_.clear();
    amc_->set_video_delay_limited_ms(1000);
    write_header_locked(l);
    if (have_blackout)
      hw::write_text(kBlackout, norm(blackout));
    level_ready_ = false;
    still_due_ = shown_;
    cover_due_ = shown_;
    ui_hold_ = shown_;
    ui_hold_until_ = 0;
    flushed_us_ = mono_us();
    min_level_ = stream_mode() ? 10.0 : 5.0;
    pre_decode_written_.clear();
    // Not Kodi's 90 % of the decoder buffer again: that is for the start of a
    // title, and after a seek it is 0.4 s of black under Dolby Vision.
    if (shown_)
      set_ready_locked("seek");
    MAML_LOGI(TAG, "flushed for %.3f s", new_start_pts_us / 1e6);
    cv_.notify_all();
  }

  void pause(bool paused) override
  {
    std::unique_lock<std::mutex> l(m_);
    if (!paused && !shown_ && (decoder_open_ || lazy_) && !failed_) {
      // Before the first picture: the mode set at the first frame and the
      // HDMI settle come before anything plays (the pacing thread does
      // both). A buffer gate still closed is opened now: the core has
      // prerolled. Feeding goes on while this call waits, and may be what
      // opens the decoder.
      int64_t frame_deadline = mono_us() + 2000000;
      while (!stop_ && !failed_ && !mode_started_ && mono_us() < frame_deadline) {
        if (decoder_open_ && !level_ready_ && force_ready_on_start_) {
          set_ready_locked("start of playback");
          frame_deadline = mono_us() + 2000000;
        }
        cv_.wait_for(l, std::chrono::milliseconds(5));
      }
      int64_t settle_deadline = mono_us() + 15000000;
      while (!stop_ && mode_started_ && !shown_ && mono_us() < settle_deadline)
        cv_.wait_for(l, std::chrono::milliseconds(10));
      if (!shown_)
        MAML_LOGW(TAG, "playback starts before the first picture (no frame within 2 s)");
    }
    paused_ = paused;
    if (!paused)
      freerun_t0_ = 0;
    cv_.notify_all();
  }

  int set_rect(int x, int y, int w, int h) override
  {
    if (!ctx_.display)
      return kOk;
    return ctx_.display->set_rect(x, y, w, h);
  }

  void set_ui_visible(bool visible) override
  {
    std::lock_guard<std::mutex> l(m_);
    ui_visible_ = visible;
    apply_ui_locked();
  }

  int set_speed(double speed) override
  {
    if (speed < 0.5 || speed > 2.0)
      return MAML_ERR_UNSUPPORTED;
    std::lock_guard<std::mutex> l(m_);
    speed_ = speed;
    freerun_t0_ = 0;
    return kOk;
  }

  void close() override
  {
    {
      std::lock_guard<std::mutex> l(m_);
      if (closed_)
        return;
      closed_ = true;
      stop_ = true;
      cv_.notify_all();
    }
    if (pacer_.joinable())
      pacer_.join();
    std::unique_lock<std::mutex> l(m_);
    close_decoder_locked();
  }

  VideoStats stats() override
  {
    std::lock_guard<std::mutex> l(m_);
    VideoStats s = stats_;
    s.buffered_us = buffered_us_locked();
    s.buffer_level_percent = static_cast<int>(level_);
    s.last_pts_us = last_released_pts_;
    return s;
  }

 private:
  // ---------------------------------------------------------------- setup

  int choose_codec()
  {
    switch (cp_->codec_id) {
    case AV_CODEC_ID_HEVC:
      codec_ = Codec::Hevc;
      break;
    case AV_CODEC_ID_H264:
      // AMLCodec: High 10, High 4:2:2 and High 4:4:4 are not decoded.
      if (cp_->profile == 110 || cp_->profile == 122 || cp_->profile == 244 || cp_->profile == 44) {
        MAML_LOGE(TAG, "H.264 profile %d is not supported by the decoder", cp_->profile);
        return MAML_ERR_UNSUPPORTED;
      }
      codec_ = Codec::H264;
      break;
    case AV_CODEC_ID_AV1:
      codec_ = Codec::Av1;
      break;
    case AV_CODEC_ID_MPEG1VIDEO:
    case AV_CODEC_ID_MPEG2VIDEO:
      codec_ = Codec::Mpeg2;
      break;
    case AV_CODEC_ID_VC1:
      codec_ = Codec::Vc1Adv;
      break;
    case AV_CODEC_ID_WMV3:
      codec_ = Codec::Vc1Simple;
      break;
    default:
      MAML_LOGE(TAG, "codec %s is not supported", avcodec_get_name(cp_->codec_id));
      return MAML_ERR_UNSUPPORTED;
    }
    return kOk;
  }

  int make_header()
  {
    const uint8_t *ed = cp_->extradata;
    size_t es = static_cast<size_t>(cp_->extradata_size);
    header_.clear();
    switch (codec_) {
    case Codec::Hevc: {
      Bytes sps;
      if (ed && es && !hevc_extradata_to_annexb(ed, es, &header_, &length_size_, &sps)) {
        MAML_LOGE(TAG, "HEVC extradata (%zu bytes) could not be read", es);
        return MAML_ERR_INVALID;
      }
      if (!ed || !es)
        length_size_ = 0;
      if (!sps.empty())
        apply_sps(sps);
      break;
    }
    case Codec::H264:
      if (ed && es && !avc_extradata_to_annexb(ed, es, &header_, &length_size_)) {
        MAML_LOGE(TAG, "H.264 extradata (%zu bytes) could not be read", es);
        return MAML_ERR_INVALID;
      }
      if (!ed || !es)
        length_size_ = 0;
      break;
    case Codec::Vc1Adv:
    case Codec::Vc1Simple:
      header_ = vc1_header(codec_ == Codec::Vc1Adv ? Vc1Kind::Advanced : Vc1Kind::Simple, ed, es, cp_->width,
                           cp_->height);
      break;
    default:
      break;  // AV1 and MPEG-2: no header (AMLCodec writes none)
    }
    return kOk;
  }

  // The SPS colour description confirms or corrects what the container said.
  void apply_sps(const Bytes &sps)
  {
    HevcSpsInfo s = parse_hevc_sps(sps.data(), sps.size());
    if (!s.valid)
      return;
    bool changed = false;
    if (s.bit_depth != info_.bit_depth) {
      info_.bit_depth = s.bit_depth;
      changed = true;
    }
    if (s.colour_description && info_.hdr == HdrType::Sdr) {
      if (s.transfer == 16) {
        info_.hdr = HdrType::Hdr10;
        info_.color_trc = "smpte2084";
        changed = true;
      } else if (s.transfer == 18) {
        info_.hdr = HdrType::Hlg;
        info_.color_trc = "arib-std-b67";
        changed = true;
      }
    }
    MAML_LOGI(TAG, "SPS: %dx%d %d-bit, transfer %d primaries %d%s", s.width, s.height, s.bit_depth, s.transfer,
              s.colour_primaries, changed ? " (video info updated)" : "");
    if (changed)
      info_changed_ = true;
  }

  void decide_dv()
  {
    const DvConfig &dv = info_.dv;
    bool is_dv = codec_ == Codec::Hevc && dv.present && dv.profile > 0 && dv.rpu_present;
    bool sink_dv = !drm_ || dv_cap_ > 0;
    dv_off_ = false;
    if (is_dv && vp_.dv_policy == DvPolicy::Off) {
      dv_off_ = true;
      is_dv = false;
      MAML_LOGI(TAG, "dv off: base layer only, NAL 62/63 removed");
    } else if (is_dv && !sink_dv && dv.profile != 5) {
      dv_off_ = true;
      is_dv = false;
      MAML_LOGW(TAG, "the sink has no Dolby Vision: base layer only");
    }
    if (dv_off_ && info_.hdr == HdrType::DolbyVision) {
      // The base layer's own signal (dvcC bl_signal_compatibility_id).
      info_.hdr = dv.bl_compat_id == 4 ? HdrType::Hlg
                  : (dv.bl_compat_id == 1 || dv.bl_compat_id == 6) ? HdrType::Hdr10
                                                                    : HdrType::Sdr;
      info_.fel = false;
      info_changed_ = true;
    }
    dv_ = is_dv;
    has_el_ = dv_ && dv.el_present && (dv.profile == 4 || dv.profile == 7);
    fel_ = false;
    lazy_ = false;
    if (has_el_) {
      switch (vp_.dv_policy) {
      case DvPolicy::Fel:
        fel_ = true;
        info_.fel_source = "policy";
        break;
      case DvPolicy::Mel:
        fel_ = false;
        info_.fel_source = "policy";
        break;
      default:
        lazy_ = true;
        fel_ = info_.fel;  // until the RPU says
        break;
      }
      info_.fel = fel_;
    }
  }

  bool stream_mode() const { return dec_mode_ == kModeStream; }

  // ------------------------------------------------------- open (Kodi order)

  int open_decoder_locked(std::unique_lock<std::mutex> &l)
  {
    if (decoder_open_)
      return kOk;
    if (info_changed_ && ctx_.hooks) {
      ctx_.hooks->update_video_info(info_);
      info_changed_ = false;
    }
    dec_mode_ = kModeFrame;
    if (codec_ == Codec::Vc1Adv || codec_ == Codec::Vc1Simple)
      dec_mode_ = kModeSingle;
    if (dv_ && fel_)
      dec_mode_ = kModeStream;
    min_level_ = stream_mode() ? 10.0 : 5.0;

    // 1. OpenAmlVideo (:2631)
    fq_ = FrameQueue::create();
    if (fq_->open() != 0)
      return MAML_ERR_DEVICE;
    // 2. ShowMainVideo(false)
    sysfs_.write(kDisableVideo, "1");
    // 7. the CRTC properties (:2398-2462)
    if (drm_) {
      if (sink_hdr10plus_)
        drm_->set(DrmObj::Crtc, "enable_hdr10plus", 1);
      if (dv_) {
        drm_->set(DrmObj::Crtc, "dv_enable", 1);
        drm_->set(DrmObj::Crtc, "dv_ll_policy", kDvLlDisable);  // TV-led (DV-Std), as the box's Kodi
        drm_->set(DrmObj::Crtc, "dv_policy", kDvFollowSource);
        drm_->set(DrmObj::Crtc, "enable_hdr10plus", 0);
        if (fel_) {
          drm_->set_string(DrmObj::Crtc, "dv_debug", "enable_fel 1");
          drm_->set_string(DrmObj::Crtc, "dv_debug", "enable_mel 1");
        }
      } else {
        clear_stale_dv_locked();
        drm_->set(DrmObj::Crtc, "dv_enable", 0);
      }
    }
    // 8. decoder module parameters
    std::string tmp;
    if (hw::read_text(kDecControl, &tmp))
      sysfs_.write(kDecControl, "4");
    if (codec_ == Codec::Hevc)
      sysfs_.write(kNalSkip, stream_mode() ? "1" : "2");
    if (codec_ == Codec::Av1 && cp_->width <= 4096 && hw::read_text(kAv1FrontBack, &tmp))
      sysfs_.write(kAv1FrontBack, "0");
    // 10. the vfm map, SINGLE mode only
    if (dec_mode_ == kModeSingle)
      set_vfm_default();

    CodecInitParams p;
    p.width = static_cast<unsigned>(cp_->width);
    p.height = static_cast<unsigned>(cp_->height);
    if (info_.frame_rate.num > 0 && info_.frame_rate.den > 0)
      p.rate = static_cast<unsigned>(0.5 + static_cast<double>(kUnitFreq) * info_.frame_rate.den / info_.frame_rate.num);
    AVRational ratio = av_d2q(1, SHRT_MAX);
    p.ratio = (static_cast<uint32_t>(ratio.num) << 16) | static_cast<uint32_t>(ratio.den);
    p.ratio64 = (static_cast<uint64_t>(ratio.num) << 32) | static_cast<uint64_t>(ratio.den);
    p.param = kExternalPts;
    p.dec_mode = dec_mode_;
    p.video_path = kPathAmlvideoAmvideo;
    p.dv_enable = dv_ ? 1 : 0;
    p.noblock = 0;
    switch (codec_) {
    case Codec::Hevc: p.video_type = kVfHevc; p.format = kDfHevc; break;
    case Codec::H264: p.video_type = kVfH264; p.format = kDfH264; break;
    case Codec::Av1: p.video_type = kVfAv1; p.format = kDfAv1; break;
    case Codec::Mpeg2: p.video_type = kVfMpeg12; p.format = kDfUnknown; break;
    case Codec::Vc1Adv: p.video_type = kVfVc1; p.format = kDfWvc1; break;
    case Codec::Vc1Simple: p.video_type = kVfVc1; p.format = kDfWmv3; break;
    default: return MAML_ERR_UNSUPPORTED;
    }
    amc_ = AmCodec::create();
    if (hw::fake())
      fake_amcodec_set_signal(info_.hdr == HdrType::Hlg ? "hlg"
                              : (info_.hdr == HdrType::Hdr10 || info_.hdr == HdrType::Hdr10Plus) ? "hdr10"
                                                                                                 : "sdr");
    std::string handles;
    // 11. codec_init
    int r = amc_->init(p, &handles);
    if (r != 0) {
      MAML_LOGE(TAG, "codec_init %s failed (%d)", codec_name(codec_), r);
      amc_.reset();
      close_decoder_locked();
      return MAML_ERR_DEVICE;
    }
    decoder_open_ = true;
    MAML_LOGI(TAG, "codec_init %s %ux%u rate %u dec_mode %s dv_enable %d%s: %s", codec_name(codec_), p.width,
              p.height, p.rate, dec_mode_name(dec_mode_), p.dv_enable,
              dv_ ? (has_el_ ? (fel_ ? " FEL" : " MEL") : "") : "", handles.c_str());
    amc_->pause();
    // 12. control calls
    amc_->set_cntl_mode(kTrickmodeNone);
    amc_->set_video_delay_limited_ms(1000);
    amc_->set_cntl_avthresh(kAvSyncThresh);
    amc_->set_cntl_syncthresh(0);
    // 13. tsync off: A/V sync is ours
    sysfs_.write(kTsync, "0");
    // 14. pre_header_feeding
    write_header_locked(l);
    // 15. freerun
    sysfs_.write(kFreerun, "1");

    if (ctx_.hooks) {
      ctx_.hooks->update_output("video_decoder", json_quote(handles));
      ctx_.hooks->update_output("video_dec_mode", json_quote(dec_mode_name(dec_mode_)));
      ctx_.hooks->update_output(
          "dolby_vision",
          json_quote(dv_ ? (has_el_ ? (fel_ ? "FEL" : "MEL") : "single layer") : (dv_off_ ? "off" : "none")));
    }
    cv_.notify_all();
    return kOk;
  }

  void set_vfm_default()
  {
    std::string m;
    if (!hw::read_text(kVfmMap, &m))
      return;
    size_t a = m.find("default {");
    if (a == std::string::npos)
      return;
    size_t b = m.find('}', a);
    std::string line = m.substr(a + 9, b - a - 9);
    // "decoder(0) amvideo" -> "decoder amvideo"
    std::string clean;
    for (size_t i = 0; i < line.size(); i++) {
      if (line[i] == '(') {
        while (i < line.size() && line[i] != ')')
          i++;
        continue;
      }
      clean += line[i];
    }
    size_t s = clean.find_first_not_of(' '), e = clean.find_last_not_of(' ');
    vfm_default_before_ = s == std::string::npos ? "" : clean.substr(s, e - s + 1);
    sysfs_.write(kVfmMap, "rm default");
    sysfs_.write(kVfmMap, "add default decoder amlvideo deinterlace amvideo");
    vfm_written_ = true;
  }

  void write_header_locked(std::unique_lock<std::mutex> &l)
  {
    if (header_.empty())
      return;
    int done = 0, tries = 0, size = static_cast<int>(header_.size());
    while (done < size && tries < 100) {
      int w = amc_->write(header_.data() + done, size - done);
      if (w < 0) {
        if (errno != EAGAIN)
          break;
        tries++;
        l.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(kRwWaitMs));
        l.lock();
        continue;
      }
      done += w;
    }
    if (done < size)
      MAML_LOGW(TAG, "header write incomplete: %d of %d bytes", done, size);
  }

  // ------------------------------------------------------------- feeding

  int convert(const Packet &p)
  {
    const uint8_t *in = p.pkt ? p.pkt->data : nullptr;
    size_t size = p.pkt ? static_cast<size_t>(p.pkt->size) : 0;
    if (!in || !size)
      return kOk;
    Unit u;
    u.pts_us = p.pts_us;
    switch (codec_) {
    case Codec::Hevc: {
      HevcAuOptions o;
      o.remove_dovi = dv_off_;
      o.remove_hdr10plus = !sink_hdr10plus_;
      HevcAuStats st;
      Bytes rpu;
      if (!hevc_au_to_annexb(in, size, length_size_, o, &u.data, &st, lazy_ && !lazy_decided_ ? &rpu : nullptr))
        return MAML_ERR_INVALID;
      if (!rpu.empty())
        decide_from_rpu(rpu);
      if (st.hdr10plus_sei && !hdr10plus_seen_) {
        hdr10plus_seen_ = true;
        MAML_LOGI(TAG, "HDR10+ SEI present; the sink %s", sink_hdr10plus_ ? "takes HDR10+" : "has no HDR10+: removed");
        if (info_.hdr == HdrType::Hdr10) {
          info_.hdr = HdrType::Hdr10Plus;
          if (ctx_.hooks)
            ctx_.hooks->update_video_info(info_);
        }
      }
      break;
    }
    case Codec::H264:
      if (!avc_au_to_annexb(in, size, length_size_, &u.data))
        return MAML_ERR_INVALID;
      break;
    case Codec::Av1:
      if (!av1_frame_to_aml(in, size, &u.data))
        return MAML_ERR_INVALID;
      break;
    case Codec::Mpeg2:
      mpeg12_frame_to_aml(in, size, &u.data);
      break;
    case Codec::Vc1Adv:
    case Codec::Vc1Simple:
      vc1_frame_to_aml(codec_ == Codec::Vc1Adv ? Vc1Kind::Advanced : Vc1Kind::Simple, cp_->extradata,
                       static_cast<size_t>(cp_->extradata_size), cp_->width, cp_->height, p.keyframe, in, size,
                       &u.data);
      break;
    default:
      return MAML_ERR_UNSUPPORTED;
    }
    if (sink_hdr10plus_ && p.pkt) {
      size_t sd_size = 0;
      const uint8_t *sd = av_packet_get_side_data(p.pkt, AV_PKT_DATA_DYNAMIC_HDR10_PLUS, &sd_size);
      if (sd && sd_size >= sizeof(AVDynamicHDRPlus)) {
        uint8_t *t35 = nullptr;
        size_t t35_size = 0;
        if (av_dynamic_hdr_plus_to_t35(reinterpret_cast<const AVDynamicHDRPlus *>(sd), &t35, &t35_size) == 0) {
          // AMLCodec checks in country code, provider code and oriented
          // code before the application data.
          static const uint8_t prefix[5] = {0xb5, 0x00, 0x3c, 0x00, 0x01};
          u.hdr10p.assign(prefix, prefix + 5);
          u.hdr10p.insert(u.hdr10p.end(), t35, t35 + t35_size);
          av_free(t35);
        }
      }
    }
    if (header_every_packet_ && stats_.packets_fed + backlog_.size() > 0 && !header_.empty())
      u.data.insert(u.data.begin(), header_.begin(), header_.end());
    if (u.pts_us != kNoPts) {
      if (first_fed_pts_ == kNoPts || u.pts_us < first_fed_pts_)
        first_fed_pts_ = u.pts_us;
      if (max_fed_pts_ == kNoPts || u.pts_us > max_fed_pts_)
        max_fed_pts_ = u.pts_us;
    }
    backlog_.push_back(std::move(u));
    return kOk;
  }

  void decide_from_rpu(const Bytes &rpu)
  {
    DoviRpuInfo ri = parse_dovi_rpu(rpu.data(), rpu.size());
    if (!ri.valid || ri.el_type == DoviElType::Unknown) {
      MAML_LOGW(TAG, "first RPU not usable (%s): FEL/MEL from the configuration record",
                ri.error.empty() ? "no NLQ in it" : ri.error.c_str());
      lazy_decided_ = true;
      return;
    }
    fel_ = ri.el_type == DoviElType::Fel;
    lazy_decided_ = true;
    info_.fel = fel_;
    info_.fel_source = "rpu";
    info_changed_ = true;
    MAML_LOGI(TAG, "RPU: profile %d (guess %d), el_type %s, NLQ offset %lld/%lld/%lld vdr_in_max %.4f",
              ri.vdr_rpu_profile, ri.profile_guess, dovi_el_type_name(ri.el_type),
              static_cast<long long>(ri.nlq_offset[0]), static_cast<long long>(ri.nlq_offset[1]),
              static_cast<long long>(ri.nlq_offset[2]), ri.vdr_in_max[0]);
  }

  float level_locked(int extra, VbufState *bs)
  {
    amc_->vbuf_state(bs);
    float lv = 100.0f;
    if (bs->free_len > 0)
      lv = bs->size ? 100.0f * static_cast<float>(bs->data_len + extra) / static_cast<float>(bs->size) : 0.0f;
    level_ = std::min(100.0f, 100.0f * static_cast<float>(bs->data_len) / static_cast<float>(std::max(1, bs->size)));
    return lv;
  }

  void write_pre_decode_locked(const std::string &v)
  {
    if (!stream_mode() || v == pre_decode_written_)
      return;
    sysfs_.write(kPreDecode, v);
    pre_decode_written_ = v;
  }

  void set_ready_locked(const char *why)
  {
    if (level_ready_)
      return;
    level_ready_ = true;
    write_pre_decode_locked(std::to_string(0x1000));
    VbufState bs;
    float lv = amc_ ? level_locked(0, &bs) : 0;
    MAML_LOGI(TAG, "buffer gate open (%s): level %.1f%%", why, lv);
    cv_.notify_all();
  }

  // AddData (:2891-3039), with back pressure instead of a drop when full.
  int drain_backlog(std::unique_lock<std::mutex> &l, int64_t deadline)
  {
    while (!backlog_.empty()) {
      if (!decoder_open_)
        return kOk;
      Unit &u = backlog_.front();
      int chunk = static_cast<int>(u.data.size() - u.off);
      VbufState bs;
      float lv = level_locked(chunk, &bs);
      if (!level_ready_) {
        if (stream_mode() ? lv > 90.0f : lv > 5.0f)
          set_ready_locked("level");
        else
          write_pre_decode_locked(std::to_string(static_cast<unsigned>(bs.size / min_level_)));
      }
      if (u.off == 0 && (bs.free_len == 0 || lv >= 95.0f)) {
        if (mono_us() >= deadline)
          return kErrAgain;
        cv_.notify_all();
        l.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(kRwWaitMs));
        l.lock();
        continue;
      }
      if (!u.checked_in) {
        if (u.pts_us != kNoPts && amc_->checkin_pts_us64(static_cast<uint64_t>(u.pts_us) + kPtsBase) != 0)
          MAML_LOGW(TAG, "pts checkin failed");
        if (!u.hdr10p.empty())
          amc_->checkin_hdr10p(u.hdr10p.data(), static_cast<unsigned>(u.hdr10p.size()));
        u.checked_in = true;
      }
      int w = amc_->write(u.data.data() + u.off, chunk);
      if (w < 0) {
        if (errno != EAGAIN) {
          MAML_LOGE(TAG, "codec_write: %s", strerror(errno));
          stats_.decoder_errors++;
          backlog_.pop_front();
          return MAML_ERR_DEVICE;
        }
        if (mono_us() >= deadline)
          return kErrAgain;
        l.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(kRwWaitMs));
        l.lock();
        continue;
      }
      u.off += static_cast<size_t>(w);
      if (u.off < u.data.size())
        continue;
      bool big = u.data.size() > 50000;
      if (!u.header)
        stats_.packets_fed++;
      backlog_.pop_front();
      cv_.notify_all();
      if (big) {
        l.unlock();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        l.lock();
      }
      if (mono_us() >= deadline && !backlog_.empty())
        return kErrAgain;
    }
    return kOk;
  }

  int64_t buffered_us_locked() const
  {
    if (max_fed_pts_ == kNoPts)
      return 0;
    int64_t base = last_released_pts_ != kNoPts ? last_released_pts_ : first_fed_pts_;
    int64_t b = max_fed_pts_ - base + frame_dur_us_;
    if (drained_)
      return 0;
    return b > 0 ? b : 0;
  }

  // Not through sysfs_: force_priority reads back as a help text.
  //
  // Never between a flush and the first new picture. Any change here makes the
  // Dolby Vision driver read the metadata of the picture on screen again; the
  // decoder reset has wiped it, so the driver takes the picture for SDR and
  // switches the HDMI output to SDR and back, and the TV goes black for
  // seconds (on the box). A skip shows the controls, so this is the
  // usual case, not a rare one.
  void apply_ui_locked()
  {
    bool want = ui_visible_ && dv_ && shown_ && !closed_decoder_;
    if (want == ui_bright_ || (ui_hold_ && !closed_decoder_))
      return;
    ui_bright_ = want;
    ui_written_us_ = mono_us();
    hw::write_text(kDvPriority, want ? "1" : "0");
    hw::write_text(kDvGraphicMax, want ? kDvGraphicNits : "0");
  }

  // -------------------------------------------------------------- pacing

  void pace_loop()
  {
    pthread_setname_np(pthread_self(), "maml-vpace");
    std::unique_lock<std::mutex> l(m_);
    while (!stop_) {
      if (!decoder_open_ || failed_) {
        if (eos_ && backlog_.empty() && !decoder_open_)
          drained_ = true;
        cv_.wait_for(l, std::chrono::milliseconds(10));
        continue;
      }
      int64_t now = mono_us();
      if (ui_hold_ && ui_hold_until_ && now >= ui_hold_until_) {
        ui_hold_ = false;
        apply_ui_locked();
      }
      // DequeueBuffer, gated as GetPicture (:3374)
      VbufState bs;
      float lv = level_locked(0, &bs);
      int vfq = -1;
      while (level_ready_ && static_cast<int>(held_.size()) < kHold) {
        // Not before the first picture, which pause(false) waits for: a quiet
        // opening can stay below the level for a while.
        if (mode_started_ && !(lv > min_level_ || eos_)) {
          vfq = fq_->queued_frames();
          if (vfq <= 0)
            break;
        }
        uint32_t index = 0;
        uint64_t pts = 0;
        int r = fq_->dequeue(&index, &pts);
        if (r != 0) {
          if (r != -EAGAIN)
            MAML_LOGW(TAG, "DQBUF: %s", strerror(-r));
          break;
        }
        int64_t pts_us = pts >= kPtsBase / 2 ? static_cast<int64_t>(pts - kPtsBase) : kNoPts;
        held_.push_back({index, pts_us});
        stats_.frames_decoded++;
        last_dq_us_ = now;
        if (stats_.frames_decoded == 1)
          MAML_LOGI(TAG, "first frame: index %u pts %.3f s", index, pts_us == kNoPts ? -1.0 : pts_us / 1e6);
        if (!stream_mode())
          min_level_ = 0;  // frame mode: after the first frame any level dequeues
      }

      if (!mode_started_ && !held_.empty()) {
        mode_started_ = true;
        cv_.notify_all();
        VideoInfo vi = info_;
        l.unlock();
        double refresh = 0;
        if (ctx_.display) {
          ctx_.display->set_mode_for_video(vi);
          refresh = ctx_.display->info().refresh_hz;
        }
        l.lock();
        // At 1× with a display at least as fast as the source, hand the
        // driver at most one picture per refresh. In freerun it can consume
        // two queued pictures in a single refresh and only show the last.
        double fps = av_q2d(vi.frame_rate);
        vblank_period_us_ = fps >= 1 && refresh >= fps * 0.999
                                ? static_cast<int64_t>(1000000.0 / refresh)
                                : 0;
        // ShowMainVideo(true), after the mode, the settle and the window
        sysfs_.write(kDisableVideo, "0");
        shown_ = true;
        apply_ui_locked();
        cv_.notify_all();
        continue;
      }

      int64_t wake = now + 5000;
      // After a flush the decoder reset has taken the old picture away (the
      // Dolby Vision output goes black, menus included), so the picture at the
      // new position is shown at once, also while paused. Only that one: the
      // rest waits for pause(false).
      while (shown_ && !held_.empty() && (!paused_ || still_due_) && !stop_) {
        Held h = held_.front();
        now = mono_us();
        bool drop = false;
        bool still = paused_ && still_due_;
        uint64_t sequence = kNoVblank;
        int64_t vblank = 0;
        if (!still && speed_ == 1.0 && vblank_period_us_ && drm_ &&
            drm_->vblank(&sequence, &vblank)) {
          now = mono_us();
          int64_t phase = now - vblank;
          if (phase < 0 || phase >= 2 * vblank_period_us_) {
            // An inactive CRTC may keep returning its last timestamp.
            sequence = kNoVblank;
          } else {
            // Both sides of the window leave time for the driver's vsync work.
            const int64_t margin = vblank_period_us_ / 4;
            if (sequence == last_queued_vblank_ || phase >= vblank_period_us_ - margin) {
              wake = vblank + vblank_period_us_ + margin;
              break;
            }
            if (phase < margin) {
              wake = vblank + margin;
              break;
            }
          }
        }
        if (ctx_.sync && h.pts_us != kNoPts) {
          int64_t at = 0;
          AvSync::Decision d = ctx_.sync->schedule_frame(h.pts_us, frame_dur_us_, now, &at);
          if (d == AvSync::Decision::Wait && !still) {
            wake = std::min(wake, std::max(now + 500, at));
            break;
          }
          drop = d == AvSync::Decision::Drop;
        } else if (h.pts_us != kNoPts && !still) {
          // No AvSync: frames on the monotonic clock from the first one.
          if (!freerun_t0_) {
            freerun_t0_ = now;
            freerun_pts0_ = h.pts_us;
          }
          int64_t due = freerun_t0_ + static_cast<int64_t>((h.pts_us - freerun_pts0_) / speed_);
          if (now < due) {
            wake = std::min(wake, due);
            break;
          }
          drop = now - due > frame_dur_us_ * 2;
        }
        held_.pop_front();
        // The first picture out of the decoder after a flush goes on screen
        // even when it is before the seek target: decoding from the keyframe
        // up to the target takes most of the seek, and under Dolby Vision
        // the output is black, menus included, until a picture arrives. The
        // clock and the player still see it as skipped.
        bool cover = drop && cover_due_;
        const int queue_status = fq_->queue(h.index, drop && !cover);
        if (queue_status == 0 && (!drop || cover))
          last_queued_vblank_ = sequence;
        if (cover_due_)
          MAML_LOGI(TAG, "first picture %.3f s, %lld ms after the flush%s", h.pts_us / 1e6,
                    static_cast<long long>((now - flushed_us_) / 1000), cover ? " (before the target)" : "");
        if (cover_due_)
          ui_hold_until_ = now + kUiSettleUs;
        cover_due_ = false;
        if (!drop && still_due_ && flushed_us_)
          MAML_LOGI(TAG, "target picture %.3f s, %lld ms after the flush", h.pts_us / 1e6,
                    static_cast<long long>((now - flushed_us_) / 1000));
        if (!drop)
          still_due_ = false;
        if (drop)
          stats_.frames_dropped++;
        else
          stats_.frames_released++;
        if (h.pts_us != kNoPts)
          last_released_pts_ = h.pts_us;
        last_dq_us_ = now;
        PlayerHooks *hooks = ctx_.hooks;
        AvSync *sync = ctx_.sync;
        l.unlock();
        if (sync && h.pts_us != kNoPts)
          sync->frame_released(h.pts_us, now, drop);
        if (hooks && h.pts_us != kNoPts)
          hooks->on_video_frame(h.pts_us, now, drop);
        l.lock();
      }

      // drained: end of stream, nothing to write, nothing held, the
      // decoder idle with no frame waiting for 300 ms
      if (eos_ && backlog_.empty() && held_.empty() && !drained_) {
        if (vfq < 0)
          vfq = fq_->queued_frames();
        if (vfq <= 0 && mono_us() - last_dq_us_ > 300000) {
          drained_ = true;
          MAML_LOGI(TAG, "drained: %llu frames released, %llu dropped",
                    static_cast<unsigned long long>(stats_.frames_released),
                    static_cast<unsigned long long>(stats_.frames_dropped));
        }
      }

      int64_t wait = std::max<int64_t>(500, std::min<int64_t>(wake - mono_us(), 2000));
      cv_.wait_for(l, std::chrono::microseconds(wait));
    }
  }

  // The kernel clears dv_status and dv_video_on in its vsync work, and only
  // while dv_enable is 1. A Dolby Vision title that was closed with no display
  // on HDMI (no vsync) leaves them set, and then HDR10 goes out as SDR
  // (measured on the box). Runs before a title without DV.
  void clear_stale_dv_locked()
  {
    if (!dv_busy())
      return;
    int64_t t0 = mono_us();
    drm_->set(DrmObj::Crtc, "dv_enable", 1);
    while (dv_busy() && mono_us() - t0 < 3000000)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    MAML_LOGW(TAG, "Dolby Vision was still on from an earlier title: %s after %lld ms",
              dv_busy() ? "NOT cleared" : "cleared", static_cast<long long>((mono_us() - t0) / 1000));
  }

  bool dv_busy()
  {
    return drm_->get_long(DrmObj::Crtc, "dv_status") > 0 || drm_->get_long(DrmObj::Crtc, "dv_video_on") == 1;
  }

  // -------------------------------------------------- close (Kodi order)

  void close_decoder_locked()
  {
    if (closed_decoder_)
      return;
    closed_decoder_ = true;
    apply_ui_locked();
    long dv_policy_now = drm_ ? drm_->get_long(DrmObj::Crtc, "dv_policy") : -1;
    bool dv_on = drm_ && drm_->get_long(DrmObj::Crtc, "dv_enable") == 1;
    bool touched = decoder_open_ || fq_;
    if (decoder_open_ && dv_policy_now == static_cast<long>(kDvForceOutput))
      drm_->set(DrmObj::Crtc, "dv_mode", kDvModeBypass);
    if (amc_) {
      amc_->close();
      amc_.reset();
    }
    decoder_open_ = false;
    held_.clear();
    if (!touched) {
      sysfs_.restore();
      return;
    }
    sysfs_.write(kTsync, "1");
    // Without a display nothing clears the Dolby Vision state (see
    // clear_stale_dv_locked): dv_enable stays on, so the kernel can clear it
    // when the display is back.
    bool keep_dv_enable = dv_on && ctx_.display && !ctx_.display->sink_present();
    if (drm_) {
      if (keep_dv_enable)
        MAML_LOGW(TAG, "closed without a display: dv_enable stays 1 until it is back");
      if (dv_on) {
        int64_t t0 = mono_us();
        int64_t limit = keep_dv_enable ? 0 : 5000000;
        while (drm_->get_long(DrmObj::Crtc, "dv_status") != 0 && mono_us() - t0 < limit)
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        while (drm_->get_long(DrmObj::Crtc, "dv_video_on") == 1 && mono_us() - t0 < limit)
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        MAML_LOGI(TAG, "dv_status %ld dv_video_on %ld after %lld ms", drm_->get_long(DrmObj::Crtc, "dv_status"),
                  drm_->get_long(DrmObj::Crtc, "dv_video_on"), static_cast<long long>((mono_us() - t0) / 1000));
        if (dv_policy_now == static_cast<long>(kDvForceOutput))
          drm_->set(DrmObj::Crtc, "dv_policy", kDvFollowSource);
        else
          drm_->set(DrmObj::Crtc, "enable_hdr10plus", 1);
        if (!keep_dv_enable)
          drm_->set(DrmObj::Crtc, "dv_enable", 0);
      }
      drm_->set_string(DrmObj::Crtc, "dv_debug", "enable_fel 0");
      drm_->set_string(DrmObj::Crtc, "dv_debug", "enable_mel 0");
      drm_->set_string(DrmObj::Crtc, "dv_debug", "force_unmap");
    }
    sysfs_.write(kDisableVideo, "1");
    if (fq_) {
      fq_->close();
      fq_.reset();
    }
    if (vfm_written_ && !vfm_default_before_.empty()) {
      hw::write_text(kVfmMap, "rm default");
      hw::write_text(kVfmMap, "add default " + vfm_default_before_);
    }
    // What this module found: CRTC properties first, then sysfs.
    if (drm_) {
      for (size_t i = 0; i < sizeof(kCrtcProps) / sizeof(kCrtcProps[0]); i++) {
        if (crtc_saved_[i] < 0 || (keep_dv_enable && i == 0))
          continue;
        if (drm_->get_long(DrmObj::Crtc, kCrtcProps[i]) != crtc_saved_[i])
          drm_->set(DrmObj::Crtc, kCrtcProps[i], static_cast<uint64_t>(crtc_saved_[i]));
      }
    }
    sysfs_.restore();
    MAML_LOGI(TAG, "closed: %llu packets, %llu frames decoded, %llu released, %llu dropped",
              static_cast<unsigned long long>(stats_.packets_fed),
              static_cast<unsigned long long>(stats_.frames_decoded),
              static_cast<unsigned long long>(stats_.frames_released),
              static_cast<unsigned long long>(stats_.frames_dropped));
  }

  // -------------------------------------------------------------- state

  std::mutex m_;
  std::condition_variable cv_;
  std::thread pacer_;
  ModuleContext ctx_;
  VideoParams vp_;
  VideoInfo info_;
  const AVCodecParameters *cp_ = nullptr;
  Codec codec_ = Codec::None;
  Bytes header_;
  int length_size_ = 0;
  bool header_every_packet_ = false;
  bool force_ready_on_start_ = true;
  bool info_changed_ = false;

  std::unique_ptr<DrmLayer> drm_;
  long hdr_cap_ = -1, dv_cap_ = -1;
  long crtc_saved_[7] = {-1, -1, -1, -1, -1, -1, -1};
  bool sink_hdr10plus_ = false;
  bool hdr10plus_seen_ = false;

  bool dv_ = false, dv_off_ = false, has_el_ = false, fel_ = false;
  bool lazy_ = false, lazy_decided_ = false;
  int lazy_packets_ = 0;

  std::unique_ptr<AmCodec> amc_;
  std::unique_ptr<FrameQueue> fq_;
  Saved sysfs_;
  int dec_mode_ = kModeFrame;
  bool decoder_open_ = false;
  bool closed_decoder_ = false;
  bool failed_ = false;
  bool closed_ = false;
  bool stop_ = false;
  bool vfm_written_ = false;
  std::string vfm_default_before_;

  std::deque<Unit> backlog_;
  bool again_ = false;
  bool eos_ = false;
  std::atomic<bool> drained_{false};
  bool level_ready_ = false;
  float min_level_ = 5.0f;
  float level_ = 0;
  std::string pre_decode_written_;

  std::deque<Held> held_;
  bool paused_ = true;
  bool ui_visible_ = false;
  bool ui_bright_ = false;  // graphics priority is on
  bool cover_due_ = false;  // the first picture out of the decoder after a flush
  int64_t flushed_us_ = 0;
  bool ui_hold_ = false;         // from a flush until the new picture is on screen
  int64_t ui_hold_until_ = 0;    // 0: no new picture yet
  int64_t ui_written_us_ = 0;
  bool still_due_ = false;  // the first picture after a flush is still to come
  bool mode_started_ = false;
  bool shown_ = false;
  double speed_ = 1.0;
  int64_t frame_dur_us_ = 41708;
  int64_t freerun_t0_ = 0, freerun_pts0_ = 0;
  int64_t vblank_period_us_ = 0;
  uint64_t last_queued_vblank_ = kNoVblank;
  int64_t last_dq_us_ = 0;
  int64_t serial_start_pts_ = 0;
  int64_t first_fed_pts_ = kNoPts, max_fed_pts_ = kNoPts, last_released_pts_ = kNoPts;
  VideoStats stats_;
};

}  // namespace

std::unique_ptr<VideoOut> create_video_out() { return std::make_unique<AmlVideoOut>(); }

}  // namespace maml
