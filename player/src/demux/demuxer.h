// SPDX-License-Identifier: GPL-2.0-or-later
//
// Demux with libavformat: local paths (NFS mounts included), file:, http:
// and https: with request headers (Jellyfin's static stream URL).
//
// Opening never runs a full avformat_find_stream_info (measured:
// 33 s over NFS with PGS tracks). The Matroska and MP4 headers give the
// codec parameters, the frame rate and the Dolby Vision record. A probe runs
// only when the header lacks what playback needs, with the subtitle streams
// discarded and a short analyze window:
//   - the video stream has no extradata or no frame rate (MPEG-TS, raw ES);
//   - the selected audio track is DTS with an unknown profile (core, HRA or
//     MA is not in the Matroska header), probed with only that track kept.
// Seeks always go through the video stream's index (with stream -1 after the
// video was discarded, Matroska reads linearly to the target).
//
// Live television (MPEG-TS): the server may go over to another source inside
// the same connection. The timestamps then jump, and streams may appear, get
// another number or another codec. read() joins the new timestamps to the old
// ones, so that time runs on for everyone behind it, and lets the new streams
// take the place of the selected ones (Packet::format).
//
// Not thread-safe: the core's demux thread owns it, other threads use it
// only while that thread is parked. interrupt() is the exception.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

extern "C" {
#include <libavformat/avformat.h>
}

#include "common.h"
#include "media_types.h"
#include "../core/options.h"

namespace maml {

class Demuxer {
 public:
  struct Config {
    std::string url;
    HeaderList headers;
    std::string user_agent;
    int network_timeout_ms = 15000;
  };

  Demuxer();
  ~Demuxer();
  Demuxer(const Demuxer &) = delete;
  Demuxer &operator=(const Demuxer &) = delete;

  // Opens and reads the header. Returns kOk, MAML_ERR_IO (cannot open or
  // read), MAML_ERR_UNSUPPORTED (no playable stream), MAML_ERR_TIMEOUT
  // (interrupted by the deadline) or MAML_ERR_STATE (interrupted by abort).
  int open(const Config &cfg);
  void close();
  bool is_open() const { return fmt_ != nullptr; }
  bool is_network() const { return network_; }
  // True when a probe read packets during open; the read position is then
  // past the start and the core seeks before playing (also to 0).
  bool probed() const { return probed_; }

  // Blocking calls (open, read, seek, probe) return early when abort is set.
  // Thread-safe; set by the core on stop and before a seek.
  void set_abort(bool abort) { abort_ = abort; }

  int video_index() const { return video_index_; }
  int default_audio_index() const;
  const std::vector<TrackInfo> &tracks() const { return tracks_; }
  const TrackInfo *track(int index) const;
  AVStream *stream(int index) const;
  int64_t duration_ms() const;  // -1 unknown
  int64_t start_us() const { return start_us_; }  // the container's start time (0 when none)

  // The video description from the header (codec, size, rate, DV record,
  // HDR type from the transfer characteristics).
  VideoInfo video_info() const;

  // The format read() hands on with the packets of a stream; null: the header's.
  std::shared_ptr<const StreamFormat> format(int index) const
  {
    return index >= 0 && static_cast<size_t>(index) < live_streams_.size()
               ? live_streams_[static_cast<size_t>(index)].format
               : nullptr;
  }

  // Runs the DTS profile probe for an audio track when needed (see above).
  // Returns kOk also when no probe was needed. Updates tracks().
  int ensure_audio_profile(int audio_index);

  // Chooses which streams are read: the video always, the given audio and
  // subtitle stream (-1 = none). Every other stream is discarded.
  void select(int audio_index, int subtitle_index);
  int selected_audio() const { return audio_sel_; }
  int selected_subtitle() const { return sub_sel_; }

  // Seeks to the key frame at or before position_ms (title time, 0 = start),
  // on the video stream index when there is one. Returns kOk or MAML_ERR_IO.
  int seek_ms(int64_t position_ms);

  // Reads the next packet of a selected stream. Returns kOk, AVERROR_EOF at
  // the end, AVERROR_EXIT when aborted, or another AVERROR. out.pkt is
  // allocated here; the caller owns it.
  int read(Packet &out);

  // The container's time in microseconds of a timestamp in a stream's time base.
  int64_t to_us(int stream_index, int64_t ts) const;

 private:
  static int interrupt_cb(void *opaque);
  void build_tracks();
  bool needs_video_probe() const;
  int probe(int keep_audio, int64_t analyze_us);
  void dts_profile_from_parser(int audio_index);

  // ---- live sources (see the top of this file)
  struct LiveStream {
    int64_t last_us = kNoPts;  // the container's time of its last packet
    int64_t offset_us = 0;     // added to it
    bool joined = true;        // it has the offset of the newest source
    AVCodecID codec = AV_CODEC_ID_NONE;  // the format its packets were last handed on as
    bool check = false;        // video: compare the format at the next key frame
    int tries = 0;             // packets that did not tell the format
    std::shared_ptr<const StreamFormat> format;
  };
  LiveStream &live(int index);
  bool take_live(int index, const AVPacket *pkt);
  bool refresh_format(int index, const AVPacket *pkt);
  void join_time(int index, AVPacket *pkt);
  VideoInfo describe_video(int index, const AVCodecParameters *cp, AVRational rate) const;

  AVFormatContext *fmt_ = nullptr;
  std::atomic<bool> abort_{false};
  std::atomic<int64_t> deadline_mono_us_{0};  // 0 = none
  bool network_ = false;
  bool probed_ = false;
  int timeout_ms_ = 15000;
  // How long one open, probe, seek or read may take in all: 60 s by default. A NAS whose disks sleep needs
  // about 30 s before the first byte; rw_timeout ends each stalled request and ffmpeg asks again.
  int64_t patience_us() const { return static_cast<int64_t>(timeout_ms_) * 1000 * 4; }
  int video_index_ = -1;
  int audio_sel_ = -1, sub_sel_ = -1;
  int64_t start_us_ = 0;
  std::vector<TrackInfo> tracks_;

  bool live_ = false;            // a format whose timestamps may jump
  unsigned known_streams_ = 0;   // the streams there were at the open
  std::vector<LiveStream> live_streams_;
  int64_t offset_us_ = 0;        // of the newest source
  int64_t newest_us_ = kNoPts;   // the container's time of its last packet
  int64_t end_us_ = kNoPts;      // where everything handed on so far ends, in joined time
  VideoInfo live_video_;         // the video format in effect
};

// Pure helpers, exposed for the tests.
DvConfig dv_config_from(const AVCodecParameters *cp);
HdrType hdr_type_from(const AVCodecParameters *cp, const DvConfig &dv);
bool is_network_url(const std::string &url);
// The nearest standard frame rate when r is within 0.05 % of it, else r.
AVRational snap_frame_rate(AVRational r);

}  // namespace maml
