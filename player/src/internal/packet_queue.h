// SPDX-License-Identifier: GPL-2.0-or-later
//
// One packet queue per selected stream, between the demux thread and the
// stream's feeder thread. Owned by the core; modules never see a queue.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>

#include "common.h"

namespace maml {

class PacketQueue {
 public:
  PacketQueue() = default;
  ~PacketQueue();
  PacketQueue(const PacketQueue &) = delete;
  PacketQueue &operator=(const PacketQueue &) = delete;

  // Takes ownership of p.pkt; stamps p.serial with the current serial.
  void push(Packet &&p);
  // Pops the oldest packet, waiting up to timeout_ms. False on timeout,
  // abort or when empty. The caller owns the returned p.pkt
  // (av_packet_free).
  bool pop(Packet &p, int timeout_ms);
  // Frees every packet, clears eof, and starts a new serial. Returns it.
  int flush();
  // End of stream for the current serial.
  void set_eof();
  bool eof() const;
  bool empty() const;
  // Wakes every waiter; pop returns false until reset_abort.
  void abort();
  void reset_abort();

  int serial() const;
  size_t count() const;
  size_t bytes() const;
  // Media time between the first and the last pts queued (0 when fewer than
  // two packets carry a pts), plus the last packet's duration.
  int64_t duration_us() const;
  int64_t last_pts_us() const;  // kNoPts when empty

  // Called after every pop and flush, outside the lock (the core wakes the
  // demux thread with it).
  void set_on_space(std::function<void()> fn) { on_space_ = std::move(fn); }

 private:
  void recompute_locked();
  mutable std::mutex m_;
  std::condition_variable cv_;
  std::deque<Packet> q_;
  size_t bytes_ = 0;
  int serial_ = 0;
  bool eof_ = false;
  bool abort_ = false;
  int64_t first_pts_ = kNoPts, last_pts_ = kNoPts, last_dur_ = 0;
  std::function<void()> on_space_;
};

}  // namespace maml
