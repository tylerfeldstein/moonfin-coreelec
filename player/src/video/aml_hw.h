// SPDX-License-Identifier: GPL-2.0-or-later
//
// The two hardware interfaces of the video module, each with a real and a
// fake implementation (MAML_FAKE_HW=1):
//   - AmCodec: libamcodec's video calls (codec_init and the calls Kodi makes
//     around it). Video only: libamcodec's audio_* symbols resolve nowhere
//     on the box, so no audio call is ever made.
//   - FrameQueue: /dev/video10 (amlvideo), opened O_RDONLY|O_NONBLOCK, with
//     VIDIOC_DQBUF / VIDIOC_QBUF only and no format, REQBUFS or STREAMON
//     (as Kodi does).
// The fake pair is one simulated decoder: what is written through AmCodec
// comes out of FrameQueue as frames, in presentation order, with the
// checked-in pts, large increasing buffer indexes as the box gave them, a
// limited buffer pool (so the player's back pressure is real), and a record
// of every call in MAML_FAKE_HW_LOG (component "amcodec" and "v4l").
#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace maml {

// libamcodec's codec_para_t fields the player sets (AMLCodec.cpp
// codec_init_para :268-295), as plain values.
struct CodecInitParams {
  int video_type = 0;      // vformat_t (VFORMAT_HEVC ...)
  int format = 0;          // vdec_type_t (VIDEO_DEC_FORMAT_HEVC ...)
  unsigned width = 0, height = 0;
  unsigned rate = 0;       // 96000 / fps (4004 for 23.976, 4000 for 24)
  uint32_t ratio = 0;
  uint64_t ratio64 = 0;
  uintptr_t param = 0;     // EXTERNAL_PTS (1) | SYNC_OUTSIDE (2) | rotation << 16
  int dec_mode = 0;        // STREAM_TYPE_SINGLE 0, FRAME 1, STREAM 2
  int video_path = 0;      // FRAME_BASE_PATH_AMLVIDEO_AMVIDEO (1)
  int dv_enable = 0;
  int noblock = 0;
};

const char *vformat_name(int video_type);
const char *dec_mode_name(int dec_mode);

struct VbufState {
  int size = 0, data_len = 0, free_len = 0;
};

class AmCodec {
 public:
  virtual ~AmCodec() = default;
  static std::unique_ptr<AmCodec> create();  // fake when hw::fake()

  // codec_init; on success *handles describes the device nodes opened
  // ("/dev/amstream_dves_hevc, cntl /dev/amvideo"). 0 or a libamcodec error.
  virtual int init(const CodecInitParams &p, std::string *handles) = 0;
  // codec_write: bytes accepted, or -1 with errno (EAGAIN when full).
  virtual int write(const uint8_t *data, int len) = 0;
  virtual int checkin_pts_us64(uint64_t pts) = 0;
  virtual int checkin_hdr10p(const uint8_t *t35, unsigned len) = 0;
  virtual int vbuf_state(VbufState *s) = 0;
  virtual int pause() = 0;
  virtual int reset() = 0;
  virtual int close() = 0;
  virtual int set_cntl_mode(unsigned mode) = 0;
  virtual int set_video_delay_limited_ms(int ms) = 0;
  virtual int set_cntl_avthresh(unsigned thresh) = 0;
  virtual int set_cntl_syncthresh(unsigned thresh) = 0;
};

class FrameQueue {
 public:
  virtual ~FrameQueue() = default;
  static std::unique_ptr<FrameQueue> create();  // fake when hw::fake()

  virtual int open() = 0;  // 0 or -errno
  // VIDIOC_DQBUF: 0 with the buffer index and the 64-bit decoder pts
  // ((tv_sec << 32) + tv_usec), -EAGAIN when no frame, else -errno.
  virtual int dequeue(uint32_t *index, uint64_t *pts) = 0;
  // VIDIOC_QBUF of a dequeued buffer; drop sets V4L2_BUF_FLAG_DONE.
  virtual int queue(uint32_t index, bool drop) = 0;
  // AMLVIDEO_IOC_GET_VFQ: frames decoded and waiting (-1 unknown).
  virtual int queued_frames() = 0;
  virtual void close() = 0;
};

// The fake decoder's buffer size in bytes: MAML_FAKE_VBUF_SIZE, else the
// box's (15728640 for the HEVC stream buffer; the frame-mode size is
// taken the same).
int fake_vbuf_size();

// The HDMI signal the fake card reports once the first frame is out for a
// title without Dolby Vision: "hdr10", "hlg" or "sdr" (fake only).
void fake_amcodec_set_signal(const std::string &signal);

}  // namespace maml
