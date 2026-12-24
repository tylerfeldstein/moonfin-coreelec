// SPDX-License-Identifier: GPL-2.0-or-later
//
// Shared basics of libmoonfin_aml: error codes, time, the packet type every
// module receives. Owned by the core; the other modules include it and
// never change it.
#pragma once

#include <cstdint>
#include <memory>
#include <ctime>
#include <string>

extern "C" {
#include <libavcodec/packet.h>
#include <libavutil/rational.h>
}

#include "moonfin_aml.h"

namespace maml {

// Error codes: the public MAML_ERR_* values, plus one internal value.
constexpr int kOk = MAML_OK;
// "Not consumed, try again": returned by VideoOut::feed and AudioOut::write
// when their buffers are full and the timeout passed. Never reaches the API.
constexpr int kErrAgain = -100;

// No timestamp. Every time inside the player is an int64_t in microseconds of
// media time: the container's pts converted to microseconds, not shifted by
// the container's start time. The core shifts by start_us() only when it
// builds events.
constexpr int64_t kNoPts = INT64_MIN;

// CLOCK_MONOTONIC in microseconds. Every "mono" time in the interfaces uses it.
inline int64_t mono_us()
{
  timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

const char *error_name(int code);  // "invalid", "io", ...

// One demuxed packet, as the core hands it to a module.
//
// pkt is owned by the core: a module that wants to keep the data past the
// call takes its own reference with av_packet_ref or copies it. pkt->pts and
// pkt->dts are in the stream's time_base (the Params struct of the module
// gives it); pts_us/dts_us/duration_us are the same values in microseconds
// (kNoPts when missing). serial changes at every flush (seek, track switch);
// a module never sees a packet from an older serial after flush() returned.
//
// format is set once a live source replaced the stream the title was opened
// with (media_types.h): the module that takes the packet must have been opened
// for that format.
struct StreamFormat;
struct Packet {
  AVPacket *pkt = nullptr;
  int64_t pts_us = kNoPts;
  int64_t dts_us = kNoPts;
  int64_t duration_us = 0;
  int stream_index = -1;
  int serial = 0;
  bool keyframe = false;
  std::shared_ptr<const StreamFormat> format;
};

}  // namespace maml
