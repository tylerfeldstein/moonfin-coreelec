// SPDX-License-Identifier: GPL-2.0-or-later
//
// The event thread: events are queued by any thread and delivered to the
// maml_event_cb in order on this one thread, never inside an API call or
// under a player lock.
#pragma once

#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "moonfin_aml.h"

namespace maml {

class EventQueue {
 public:
  EventQueue(maml_event_cb cb, void *user);
  ~EventQueue();  // delivers what is queued, then joins

  // owned: a malloc'd buffer the event points to (subtitle bitmaps). The
  // receiver owns it once delivered; it is freed here when the event is
  // never delivered (no callback, or shutdown).
  void post(std::string json, void *owned = nullptr);
  // Blocks until every event queued so far was delivered.
  void drain();
  void shutdown();

 private:
  struct Item {
    std::string json;
    void *owned;
  };
  void loop();
  maml_event_cb cb_;
  void *user_;
  std::mutex m_;
  std::condition_variable cv_, idle_cv_;
  std::deque<Item> q_;
  bool stop_ = false;
  bool busy_ = false;
  std::thread thread_;
};

}  // namespace maml
