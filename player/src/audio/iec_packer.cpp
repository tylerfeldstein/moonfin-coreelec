// SPDX-License-Identifier: GPL-2.0-or-later
#include "iec_packer.h"

extern "C" {
#include <libavutil/dict.h>
#include <libavutil/mem.h>
}

#include "log.h"

namespace maml {
namespace audio {

int IecPacker::on_write(void *opaque, const uint8_t *buf, int size)
{
  IecPacker *self = static_cast<IecPacker *>(opaque);
  if (self->out_)
    self->out_->insert(self->out_->end(), buf, buf + size);
  return size;
}

int IecPacker::open(const AVCodecParameters *cp, AVRational time_base, int dtshd_rate)
{
  close();
  par_ = avcodec_parameters_alloc();
  if (!par_ || avcodec_parameters_copy(par_, cp) < 0)
    return AVERROR(ENOMEM);
  par_->codec_tag = 0;
  tb_ = time_base;
  dtshd_rate_ = dtshd_rate;
  tmp_ = av_packet_alloc();
  return reset();
}

int IecPacker::reset()
{
  if (mux_) {
    if (mux_->pb) {
      av_freep(&mux_->pb->buffer);
      avio_context_free(&mux_->pb);
    }
    avformat_free_context(mux_);
    mux_ = nullptr;
  }
  int r = avformat_alloc_output_context2(&mux_, nullptr, "spdif", nullptr);
  if (r < 0 || !mux_)
    return r < 0 ? r : AVERROR_MUXER_NOT_FOUND;
  AVStream *st = avformat_new_stream(mux_, nullptr);
  if (!st)
    return AVERROR(ENOMEM);
  avcodec_parameters_copy(st->codecpar, par_);
  st->codecpar->codec_tag = 0;
  st->time_base = tb_;
  const int size = 65536;
  uint8_t *buf = static_cast<uint8_t *>(av_malloc(size));
  mux_->pb = avio_alloc_context(buf, size, 1, this, nullptr, on_write, nullptr);
  if (!mux_->pb)
    return AVERROR(ENOMEM);
  AVDictionary *opts = nullptr;
  if (dtshd_rate_) {
    av_dict_set_int(&opts, "dtshd_rate", dtshd_rate_, 0);
    av_dict_set_int(&opts, "dtshd_fallback_time", -1, 0);
  }
  r = avformat_write_header(mux_, &opts);
  av_dict_free(&opts);
  return r < 0 ? r : 0;
}

int IecPacker::write(const AVPacket *pkt, std::vector<uint8_t> &out)
{
  if (!mux_)
    return AVERROR(EINVAL);
  av_packet_unref(tmp_);
  int r = av_packet_ref(tmp_, pkt);
  if (r < 0)
    return r;
  // As a test program showed: the muxer only needs the payload; timestamps would make
  // it check monotonicity across seeks.
  tmp_->stream_index = 0;
  tmp_->pts = tmp_->dts = AV_NOPTS_VALUE;
  tmp_->duration = 0;
  out_ = &out;
  r = av_write_frame(mux_, tmp_);
  avio_flush(mux_->pb);
  out_ = nullptr;
  av_packet_unref(tmp_);
  return r < 0 ? r : 0;
}

void IecPacker::close()
{
  if (mux_) {
    if (mux_->pb) {
      av_freep(&mux_->pb->buffer);
      avio_context_free(&mux_->pb);
    }
    avformat_free_context(mux_);
    mux_ = nullptr;
  }
  if (par_)
    avcodec_parameters_free(&par_);
  if (tmp_)
    av_packet_free(&tmp_);
}

}  // namespace audio
}  // namespace maml
