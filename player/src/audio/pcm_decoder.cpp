// SPDX-License-Identifier: GPL-2.0-or-later
#include "pcm_decoder.h"

#include <cstring>

extern "C" {
#include <libavutil/opt.h>
}

#include "common.h"
#include "log.h"

namespace maml {
namespace audio {

static const char *TAG = "audio";

int PcmDecoder::open(const AVCodecParameters *cp, AVRational time_base)
{
  close();
  const AVCodec *codec = avcodec_find_decoder(cp->codec_id);
  if (!codec) {
    MAML_LOGW(TAG, "no decoder for %s", avcodec_get_name(cp->codec_id));
    return MAML_ERR_UNSUPPORTED;
  }
  dec_ = avcodec_alloc_context3(codec);
  if (!dec_ || avcodec_parameters_to_context(dec_, cp) < 0)
    return MAML_ERR_NOMEM;
  dec_->pkt_timebase = time_base;
  tb_ = time_base;
  int r = avcodec_open2(dec_, codec, nullptr);
  if (r < 0) {
    MAML_LOGW(TAG, "decoder %s does not open: %s", codec->name, av_err2str(r));
    return MAML_ERR_UNSUPPORTED;
  }
  frame_ = av_frame_alloc();
  return 0;
}

void PcmDecoder::set_output(const std::vector<int> &sink_map, snd_pcm_format_t format, int rate)
{
  sink_map_ = sink_map;
  format_ = format;
  rate_ = rate;
  in_fmt_ = -1;  // set up swr again at the next frame
}

int PcmDecoder::setup_swr(const AVFrame *f)
{
  if (swr_ && in_fmt_ == f->format && in_rate_ == f->sample_rate &&
      av_channel_layout_compare(&frame_layout_, &f->ch_layout) == 0)
    return 0;
  swr_free(&swr_);
  av_channel_layout_uninit(&frame_layout_);
  av_channel_layout_copy(&frame_layout_, &f->ch_layout);
  av_channel_layout_uninit(&in_layout_);
  av_channel_layout_copy(&in_layout_, &f->ch_layout);
  if (in_layout_.order == AV_CHANNEL_ORDER_UNSPEC) {
    int n = in_layout_.nb_channels;
    av_channel_layout_uninit(&in_layout_);
    av_channel_layout_default(&in_layout_, n);
  }
  in_rate_ = f->sample_rate;
  in_fmt_ = f->format;
  plan_ = plan_for_sink(in_layout_, sink_map_);
  AVSampleFormat out_fmt = format_ == SND_PCM_FORMAT_S16_LE ? AV_SAMPLE_FMT_S16 : AV_SAMPLE_FMT_S32;
  int r = swr_alloc_set_opts2(&swr_, &plan_.mix_layout, out_fmt, rate_, &in_layout_,
                              static_cast<AVSampleFormat>(f->format), f->sample_rate, 0, nullptr);
  if (r >= 0)
    r = swr_init(swr_);
  char in_name[128] = "?";
  av_channel_layout_describe(&in_layout_, in_name, sizeof(in_name));
  MAML_LOGI(TAG, "decode %s: %s %s %d Hz -> %s %d Hz, %s", codec_name(), in_name,
            av_get_sample_fmt_name(static_cast<AVSampleFormat>(f->format)), f->sample_rate,
            snd_pcm_format_name(format_), rate_, plan_.describe().c_str());
  if (r < 0) {
    MAML_LOGW(TAG, "swresample setup failed: %s", av_err2str(r));
    swr_free(&swr_);
    return r;
  }
  return 0;
}

void PcmDecoder::emit(const AVFrame *f, std::vector<uint8_t> &out, std::vector<DecodedChunk> &chunks)
{
  if (setup_swr(f) < 0)
    return;
  int64_t pts = f->best_effort_timestamp;
  int64_t pts_us = pts == AV_NOPTS_VALUE ? kNoPts : av_rescale_q(pts, tb_, AVRational{1, 1000000});
  if (pts_us != kNoPts)
    pts_us -= swr_get_delay(swr_, 1000000);  // samples still inside the resampler come out first
  int max_out = swr_get_out_samples(swr_, f->nb_samples);
  if (max_out <= 0)
    return;
  const int mix_ch = plan_.mix_layout.nb_channels;
  const int in_bytes = format_ == SND_PCM_FORMAT_S16_LE ? 2 : 4;
  tmp_.resize(static_cast<size_t>(max_out) * mix_ch * in_bytes);
  uint8_t *dst[1] = {tmp_.data()};
  int got = swr_convert(swr_, dst, max_out, const_cast<const uint8_t **>(f->extended_data), f->nb_samples);
  if (got <= 0)
    return;
  // Lay the mix channels into the sink slots; slots without a channel stay
  // silent. S24_LE is 24 bits in the low three bytes of 32.
  const int sink_ch = static_cast<int>(sink_map_.size());
  const int out_bytes = snd_pcm_format_physical_width(format_) / 8;
  size_t base = out.size();
  out.resize(base + static_cast<size_t>(got) * sink_ch * out_bytes, 0);
  uint8_t *o = out.data() + base;
  for (int s = 0; s < got; s++) {
    for (int c = 0; c < mix_ch; c++) {
      int slot = plan_.slot_of[c];
      if (slot < 0 || slot >= sink_ch)
        continue;
      const uint8_t *src = tmp_.data() + (static_cast<size_t>(s) * mix_ch + c) * in_bytes;
      uint8_t *dp = o + (static_cast<size_t>(s) * sink_ch + slot) * out_bytes;
      if (format_ == SND_PCM_FORMAT_S16_LE) {
        memcpy(dp, src, 2);
      } else if (format_ == SND_PCM_FORMAT_S32_LE) {
        memcpy(dp, src, 4);
      } else {  // S24_LE
        int32_t v;
        memcpy(&v, src, 4);
        v >>= 8;
        memcpy(dp, &v, 4);
      }
    }
  }
  chunks.push_back({pts_us, got});
}

int PcmDecoder::decode(const AVPacket *pkt, std::vector<uint8_t> &out, std::vector<DecodedChunk> &chunks)
{
  if (!dec_)
    return AVERROR(EINVAL);
  int r = avcodec_send_packet(dec_, pkt);
  if (r < 0 && r != AVERROR(EAGAIN))
    return r;
  for (;;) {
    int rr = avcodec_receive_frame(dec_, frame_);
    if (rr < 0)
      break;
    emit(frame_, out, chunks);
    av_frame_unref(frame_);
  }
  return 0;
}

void PcmDecoder::flush()
{
  if (dec_)
    avcodec_flush_buffers(dec_);
  // A fresh resampler: its delay line belongs to the old position.
  swr_free(&swr_);
  in_fmt_ = -1;
}

void PcmDecoder::close()
{
  swr_free(&swr_);
  if (frame_)
    av_frame_free(&frame_);
  if (dec_)
    avcodec_free_context(&dec_);
  av_channel_layout_uninit(&in_layout_);
  av_channel_layout_uninit(&frame_layout_);
}

}  // namespace audio
}  // namespace maml
