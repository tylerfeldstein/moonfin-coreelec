// SPDX-License-Identifier: GPL-2.0-or-later
#include "packet_queue.h"

#include <chrono>

extern "C" {
#include <libavcodec/packet.h>
}

namespace maml {

// The queue's time span uses the decode timestamp when there is one (it is
// monotonic; pts is not with B-frames) and the pts otherwise.
static int64_t order_ts(const Packet &p)
{
  return p.dts_us != kNoPts ? p.dts_us : p.pts_us;
}

PacketQueue::~PacketQueue()
{
  flush();
}

void PacketQueue::push(Packet &&p)
{
  {
    std::lock_guard<std::mutex> l(m_);
    p.serial = serial_;
    if (p.pkt)
      bytes_ += static_cast<size_t>(p.pkt->size);
    int64_t ts = order_ts(p);
    if (ts != kNoPts) {
      if (last_pts_ == kNoPts || ts > last_pts_) {
        last_pts_ = ts;
        last_dur_ = p.duration_us;
      }
    }
    q_.push_back(std::move(p));
    p.pkt = nullptr;
    recompute_locked();
  }
  cv_.notify_all();
}

void PacketQueue::recompute_locked()
{
  first_pts_ = kNoPts;
  // The first packets of a stream may carry no timestamp; take the first
  // one that does (normally the front).
  for (const Packet &p : q_) {
    int64_t ts = order_ts(p);
    if (ts != kNoPts) {
      first_pts_ = ts;
      break;
    }
  }
  if (q_.empty()) {
    last_pts_ = kNoPts;
    last_dur_ = 0;
  }
}

bool PacketQueue::pop(Packet &p, int timeout_ms)
{
  {
    std::unique_lock<std::mutex> l(m_);
    if (!cv_.wait_for(l, std::chrono::milliseconds(timeout_ms), [&] { return abort_ || !q_.empty(); }))
      return false;
    if (abort_ || q_.empty())
      return false;
    p = std::move(q_.front());
    q_.pop_front();
    if (p.pkt)
      bytes_ -= static_cast<size_t>(p.pkt->size);
    recompute_locked();
  }
  if (on_space_)
    on_space_();
  return true;
}

int PacketQueue::flush()
{
  int s;
  {
    std::lock_guard<std::mutex> l(m_);
    for (Packet &p : q_)
      av_packet_free(&p.pkt);
    q_.clear();
    bytes_ = 0;
    eof_ = false;
    s = ++serial_;
    recompute_locked();
  }
  cv_.notify_all();
  if (on_space_)
    on_space_();
  return s;
}

void PacketQueue::set_eof()
{
  {
    std::lock_guard<std::mutex> l(m_);
    eof_ = true;
  }
  cv_.notify_all();
}

bool PacketQueue::eof() const
{
  std::lock_guard<std::mutex> l(m_);
  return eof_;
}

bool PacketQueue::empty() const
{
  std::lock_guard<std::mutex> l(m_);
  return q_.empty();
}

void PacketQueue::abort()
{
  {
    std::lock_guard<std::mutex> l(m_);
    abort_ = true;
  }
  cv_.notify_all();
}

void PacketQueue::reset_abort()
{
  std::lock_guard<std::mutex> l(m_);
  abort_ = false;
}

int PacketQueue::serial() const
{
  std::lock_guard<std::mutex> l(m_);
  return serial_;
}

size_t PacketQueue::count() const
{
  std::lock_guard<std::mutex> l(m_);
  return q_.size();
}

size_t PacketQueue::bytes() const
{
  std::lock_guard<std::mutex> l(m_);
  return bytes_;
}

int64_t PacketQueue::duration_us() const
{
  std::lock_guard<std::mutex> l(m_);
  if (first_pts_ == kNoPts || last_pts_ == kNoPts)
    return 0;
  int64_t d = last_pts_ - first_pts_ + last_dur_;
  return d > 0 ? d : 0;
}

int64_t PacketQueue::last_pts_us() const
{
  std::lock_guard<std::mutex> l(m_);
  return last_pts_;
}

}  // namespace maml
