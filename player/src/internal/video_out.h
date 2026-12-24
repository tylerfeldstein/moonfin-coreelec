// SPDX-License-Identifier: GPL-2.0-or-later
//
// The video output: decoder, Dolby Vision/HDR control and frame pacing.
// Implemented in src/video by the video track, using
// src/display for the mode and the window. The working code is
// an earlier test program; the reference is CoreELEC's Kodi, branch aml-5.15.196-22.0
// (libamcodec codec_init, Annex B with NAL 62/63 kept, the CRTC properties,
// tsync/freerun, /dev/video10 DQBUF/QBUF in dequeue order, Kodi's close order).
//
// Calls from the core. The core never calls two methods of one VideoOut at
// the same time (it holds a lock per module around every call), but the
// calls may come from different core threads: feed/feed_eos from the video
// feeder thread, the rest from the control thread. stats() and drained() are
// the exception: they may be called at any time from any thread, also while
// another method runs. So is pause(false): it waits for the first picture, and
// feed and feed_eos go on meanwhile. Internal threads (the /dev/video10 pacing thread) are
// the module's own business.
//
// Life cycle: create_video_out -> open -> { feed* | feed_eos | flush |
// pause | set_rect | set_speed }* -> close -> destroy. open is called once.
#pragma once

#include <cstdint>
#include <memory>

#include "common.h"
#include "hooks.h"
#include "media_types.h"

namespace maml {

struct VideoStats {
  // Media time held by the decoder and the frame queue that has not been
  // displayed yet (decoder buffer plus dequeued frames). The core uses it to
  // detect an underrun: packet queue empty and this below 200 ms.
  int64_t buffered_us = 0;
  int buffer_level_percent = 0;  // codec_get_vbuf_state level, 0..100
  uint64_t packets_fed = 0;
  uint64_t frames_decoded = 0;   // frames dequeued from /dev/video10
  uint64_t frames_released = 0;  // QBUF for display
  uint64_t frames_dropped = 0;   // QBUF with V4L2_BUF_FLAG_DONE
  uint64_t decoder_errors = 0;
  int64_t last_pts_us = kNoPts;  // last frame released
};

class VideoOut {
 public:
  virtual ~VideoOut() = default;

  // Opens the decoder for params (codec parameters, time base, the DV record
  // and policy), applies the DV/HDR controls, saves every sysfs value and
  // CRTC property it changes. Bitstream conversion (hvcC/avcC to Annex B,
  // NAL 62/63 kept; Profile 7 is never converted) is the module's job. The
  // module starts paused (as if pause(true)): it accepts data, decodes and
  // may show the first frame, but releases nothing more until pause(false).
  // It switches the display mode itself through ctx.display when it knows
  // the rate (fel-feeder: at the first frame). params and ctx are
  // temporaries: copy them. The pointers inside them (codecpar, hooks, sync,
  // display, options) stay valid until close. Returns kOk,
  // MAML_ERR_UNSUPPORTED (codec), MAML_ERR_DEVICE.
  virtual int open(const VideoParams &params, const ModuleContext &ctx) = 0;

  // Takes one packet (decode order, as demuxed). Returns kOk when consumed,
  // kErrAgain when the decoder buffer is full and timeout_ms passed (the core
  // offers the same packet again), or a MAML_ERR_* (the core reports it and
  // drops the packet). Must return within timeout_ms (+ a few ms) so the
  // core can flush or stop.
  virtual int feed(const Packet &packet, int timeout_ms) = 0;

  // No more packets until the next flush. The module plays out what it holds.
  virtual void feed_eos() = 0;
  // True after feed_eos once every frame was released or dropped. Thread-safe.
  virtual bool drained() = 0;

  // Drops every packet and frame it holds (codec_reset, dequeued frames
  // given back without display) and expects data from a new position: the
  // next packet is a key frame at or before new_start_pts_us. The paused
  // state is kept; when a picture was on screen, the first one at the new
  // position is shown even while paused. The core calls it on seek and after
  // a stream change, with the packet queues already flushed and AvSync
  // already reset.
  virtual void flush(int64_t new_start_pts_us) = 0;

  // Pause or resume presentation. While paused the module keeps accepting
  // and decoding data until its buffers are full, and the frame on screen
  // stays. AvSync is paused by the core at the same time. The first
  // pause(false) returns when the first picture is due, or after 2 s without
  // one.
  virtual void pause(bool paused) = 0;

  // The UI's rectangle in output pixels (maml_set_video_rect); w or h 0
  // means full screen. Forwarded to Display::set_rect, which fits the source
  // aspect. Also called once right after open with the last rectangle the
  // API was given, if any.
  virtual int set_rect(int x, int y, int w, int h) = 0;

  // Whether the UI draws controls over the video (maml_set_ui_visible).
  // Called right after open and on every change.
  virtual void set_ui_visible(bool) {}

  // Playback speed (maml_set_speed). 1.0 is normal. The module may answer
  // MAML_ERR_UNSUPPORTED; the core then keeps 1.0. AvSync gets the same value.
  virtual int set_speed(double speed) = 0;

  // Closes the decoder and puts back every sysfs value and CRTC property it
  // changed, in Kodi's close order (codec_close, tsync 1, wait for dv_status
  // and dv_video_on to clear, dv_enable 0, enable_fel 0, enable_mel 0,
  // force_unmap). Does not restore the display mode: the core calls
  // Display::restore after this. Safe to call after a failed open.
  virtual void close() = 0;

  // Counters and buffer state. Thread-safe.
  virtual VideoStats stats() = 0;
};

// Defined by the implementation in src/video.
std::unique_ptr<VideoOut> create_video_out();

}  // namespace maml
