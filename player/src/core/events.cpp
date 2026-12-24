// SPDX-License-Identifier: GPL-2.0-or-later
#include "events.h"

#include <pthread.h>

namespace maml {

EventQueue::EventQueue(maml_event_cb cb, void *user) : cb_(cb), user_(user)
{
  thread_ = std::thread([this] { loop(); });
}

EventQueue::~EventQueue()
{
  shutdown();
}

void EventQueue::post(std::string json, void *owned)
{
  if (!cb_) {
    free(owned);
    return;
  }
  {
    std::lock_guard<std::mutex> l(m_);
    if (stop_) {
      free(owned);
      return;
    }
    q_.push_back({std::move(json), owned});
  }
  cv_.notify_one();
}

void EventQueue::drain()
{
  std::unique_lock<std::mutex> l(m_);
  if (thread_.get_id() == std::this_thread::get_id())
    return;  // from inside the callback: cannot wait for itself
  idle_cv_.wait(l, [&] { return (q_.empty() && !busy_) || !thread_.joinable(); });
}

void EventQueue::shutdown()
{
  {
    std::lock_guard<std::mutex> l(m_);
    stop_ = true;
  }
  cv_.notify_one();
  if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id())
    thread_.join();
  std::lock_guard<std::mutex> l(m_);
  for (Item &it : q_)
    free(it.owned);
  q_.clear();
}

void EventQueue::loop()
{
  pthread_setname_np(pthread_self(), "maml-events");
  std::unique_lock<std::mutex> l(m_);
  for (;;) {
    cv_.wait(l, [&] { return stop_ || !q_.empty(); });
    if (q_.empty()) {
      idle_cv_.notify_all();
      if (stop_)
        return;
      continue;
    }
    Item it = std::move(q_.front());
    q_.pop_front();
    busy_ = true;
    l.unlock();
    cb_(user_, it.json.c_str());
    l.lock();
    busy_ = false;
    if (q_.empty())
      idle_cv_.notify_all();
  }
}

}  // namespace maml
