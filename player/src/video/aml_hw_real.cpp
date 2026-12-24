// SPDX-License-Identifier: GPL-2.0-or-later
//
// AmCodec on libamcodec and FrameQueue on /dev/video10 (the box). Ported
// from an earlier test program and CoreELEC Kodi aml-5.15.196-22.0 @ 7f0e2c6a
// AMLCodec.cpp (OpenAmlVideo :2631-2646, DequeueBuffer :3329-3372,
// ReleaseFrame :3250-3294, GetPicture's AMLVIDEO_IOC_GET_VFQ), Copyright
// (C) 2005-2018 Team Kodi, https://kodi.tv, GPL-2.0-or-later.
//
// This program is free software; you can redistribute it and/or modify it
// under the terms of the GNU General Public License as published by the Free
// Software Foundation; either version 2 of the License, or (at your option)
// any later version.
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

extern "C" {
#include <codec.h>
}

#include "aml_hw.h"
#include "hw.h"
#include "log.h"

namespace maml {

namespace {

constexpr const char *TAG = "video";
// AMLCodec.h:61
#define AMLVIDEO_IOC_GET_VFQ _IOR('V', 0x01, int)

std::string fd_target(int fd)
{
  if (fd < 0)
    return "-";
  char p[64], l[256] = {0};
  snprintf(p, sizeof(p), "/proc/self/fd/%d", fd);
  ssize_t n = readlink(p, l, sizeof(l) - 1);
  return n > 0 ? std::string(l, static_cast<size_t>(n)) : "?";
}

class RealAmCodec final : public AmCodec {
 public:
  ~RealAmCodec() override { close(); }

  int init(const CodecInitParams &p, std::string *handles) override
  {
    memset(&c_, 0, sizeof(c_));
    c_.handle = -1;
    c_.cntl_handle = -1;
    c_.sub_handle = -1;
    c_.audio_utils_handle = -1;
    c_.has_video = 1;
    c_.noblock = p.noblock;
    c_.video_pid = -1;
    c_.video_type = p.video_type;
    c_.stream_type = STREAM_TYPE_ES_VIDEO;
    c_.am_sysinfo.format = static_cast<unsigned>(p.format);
    c_.am_sysinfo.width = p.width;
    c_.am_sysinfo.height = p.height;
    c_.am_sysinfo.rate = p.rate;
    c_.am_sysinfo.ratio = p.ratio;
    c_.am_sysinfo.ratio64 = p.ratio64;
    c_.am_sysinfo.param = reinterpret_cast<void *>(p.param);
    c_.dec_mode = static_cast<dec_mode_t>(p.dec_mode);
    c_.video_path = static_cast<enum FRAME_BASE_VIDEO_PATH>(p.video_path);
    c_.dv_enable = p.dv_enable;
    int r = codec_init(&c_);
    if (r != CODEC_ERROR_NONE) {
      MAML_LOGE(TAG, "codec_init failed: 0x%x", -r);
      return r;
    }
    open_ = true;
    if (handles)
      *handles = fd_target(c_.handle) + ", cntl " + fd_target(c_.cntl_handle);
    return 0;
  }

  int write(const uint8_t *data, int len) override
  {
    return codec_write(&c_, const_cast<uint8_t *>(data), len);
  }
  int checkin_pts_us64(uint64_t pts) override { return codec_checkin_pts_us64(&c_, pts); }
  int checkin_hdr10p(const uint8_t *t35, unsigned len) override
  {
    c_.hdr10p_data.pointer = const_cast<uint8_t *>(t35);
    c_.hdr10p_data.len = len;
    return codec_checkin_hdr10p_data(&c_);
  }
  int vbuf_state(VbufState *s) override
  {
    buf_status bs{};
    int r = codec_get_vbuf_state(&c_, &bs);
    s->size = bs.size;
    s->data_len = bs.data_len;
    s->free_len = bs.free_len;
    return r;
  }
  int pause() override { return codec_pause(&c_); }
  int reset() override { return codec_reset(&c_); }
  int close() override
  {
    if (!open_)
      return 0;
    open_ = false;
    return codec_close(&c_);
  }
  int set_cntl_mode(unsigned mode) override { return codec_set_cntl_mode(&c_, mode); }
  int set_video_delay_limited_ms(int ms) override { return codec_set_video_delay_limited_ms(&c_, ms); }
  int set_cntl_avthresh(unsigned t) override { return codec_set_cntl_avthresh(&c_, t); }
  int set_cntl_syncthresh(unsigned t) override { return codec_set_cntl_syncthresh(&c_, t); }

 private:
  codec_para_t c_{};
  bool open_ = false;
};

class RealFrameQueue final : public FrameQueue {
 public:
  ~RealFrameQueue() override { close(); }

  int open() override
  {
    fd_ = ::open("/dev/video10", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
      int e = errno;
      MAML_LOGE(TAG, "open /dev/video10: %s", strerror(e));
      return -e;
    }
    return 0;
  }

  int dequeue(uint32_t *index, uint64_t *pts) override
  {
    v4l2_buffer vb{};
    vb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    vb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd_, VIDIOC_DQBUF, &vb) < 0)
      return -errno;
    *index = vb.index;
    *pts = (static_cast<uint64_t>(static_cast<uint32_t>(vb.timestamp.tv_sec)) << 32) +
           static_cast<uint32_t>(vb.timestamp.tv_usec);
    return 0;
  }

  int queue(uint32_t index, bool drop) override
  {
    v4l2_buffer vb{};
    vb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    vb.index = index;
    if (drop)
      vb.flags |= V4L2_BUF_FLAG_DONE;
    if (ioctl(fd_, VIDIOC_QBUF, &vb) < 0) {
      int e = errno;
      MAML_LOGW(TAG, "QBUF %u failed: %s", index, strerror(e));
      return -e;
    }
    return 0;
  }

  int queued_frames() override
  {
    int n = 0;
    return ioctl(fd_, AMLVIDEO_IOC_GET_VFQ, &n) == 0 ? n : -1;
  }

  void close() override
  {
    if (fd_ >= 0)
      ::close(fd_);
    fd_ = -1;
  }

 private:
  int fd_ = -1;
};

}  // namespace

std::unique_ptr<AmCodec> create_fake_amcodec();      // aml_hw_fake.cpp
std::unique_ptr<FrameQueue> create_fake_frame_queue();

std::unique_ptr<AmCodec> AmCodec::create()
{
  if (hw::fake())
    return create_fake_amcodec();
  return std::make_unique<RealAmCodec>();
}

std::unique_ptr<FrameQueue> FrameQueue::create()
{
  if (hw::fake())
    return create_fake_frame_queue();
  return std::make_unique<RealFrameQueue>();
}

const char *vformat_name(int t)
{
  switch (t) {
  case VFORMAT_MPEG12: return "MPEG12";
  case VFORMAT_MPEG4: return "MPEG4";
  case VFORMAT_H264: return "H264";
  case VFORMAT_VC1: return "VC1";
  case VFORMAT_H264_4K2K: return "H264_4K2K";
  case VFORMAT_HEVC: return "HEVC";
  case VFORMAT_VP9: return "VP9";
  case VFORMAT_AV1: return "AV1";
  default: return "OTHER";
  }
}

const char *dec_mode_name(int m)
{
  switch (m) {
  case STREAM_TYPE_SINGLE: return "SINGLE";
  case STREAM_TYPE_FRAME: return "FRAME";
  case STREAM_TYPE_STREAM: return "STREAM";
  default: return "?";
  }
}

}  // namespace maml
