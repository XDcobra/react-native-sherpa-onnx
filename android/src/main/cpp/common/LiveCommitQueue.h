#pragma once

#include "SoReleaseNoThrow.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

namespace sherpaonnx {

// Reserve in publication order under the entry's data lock. Complete after
// releasing all entry locks. A single drainer calls out without any locks, so a
// listener can append to this or another buffer. A reentrant append queues its
// notification and returns without waiting for the current listener to finish.
template <class Payload>
class LiveCommitQueue {
  enum class State { Pending, Ready, Cancelled };
  struct Item {
    Payload payload;
    State state = State::Pending;
  };

 public:
  // References stay valid until complete() is called. The uncontended path
  // uses an inline slot. Only overlapping commits need the overflow queue.
  class Ticket {
    friend class LiveCommitQueue;
    Item *item_ = nullptr;

   public:
    Ticket() = default;
    Ticket(const Ticket &) = delete;
    Ticket &operator=(const Ticket &) = delete;
  };

  Payload &reserve(Ticket &ticket, Payload payload) {
    if (!first_ && pending_.empty()) {
      first_.emplace(Item{std::move(payload)});
      ticket.item_ = &*first_;
    } else {
      pending_.push_back(Item{std::move(payload)});
      ticket.item_ = &pending_.back();
    }
    return ticket.item_->payload;
  }

  template <class Notify>
  void complete(std::mutex &mutex, Ticket &ticket, bool deliver, Notify notify) {
    if (!ticket.item_) return;
    std::unique_lock<std::mutex> lock(mutex);
    ticket.item_->state = deliver ? State::Ready : State::Cancelled;
    ticket.item_ = nullptr;
    if (draining_.load(std::memory_order_relaxed)) return;
    draining_.store(true, std::memory_order_relaxed);
    // The guard normally runs under the data lock. The flag is atomic so
    // unwinding can also reset it if reacquiring the lock throws.
    const struct ResetDraining {
      std::atomic<bool> &flag;
      ~ResetDraining() { flag.store(false, std::memory_order_relaxed); }
    } reset{draining_};
    while (first_ || !pending_.empty()) {
      Item &item = first_ ? *first_ : pending_.front();
      if (item.state == State::Pending) break;
      const bool ready = item.state == State::Ready;
      Payload payload = std::move(item.payload);
      if (first_) first_.reset();
      else pending_.pop_front();
      lock.unlock();
      if (ready) invokeObserver([&] { notify(payload); });
      lock.lock();
    }
  }

  template <class Callback>
  static void invokeObserver(Callback &&callback) noexcept {
    // Publication has already succeeded and the drainer may be another writer.
    // Isolate observer failures so the remaining listeners and commits run.
    try {
      callback();
    } catch (const std::exception &e) {
      SoLogCleanupFailure("live commit observer failed", e.what());
    } catch (...) {
      SoLogCleanupFailure("live commit observer failed", "unknown exception");
    }
  }

 private:
  std::optional<Item> first_;
  std::deque<Item> pending_;
  std::atomic<bool> draining_{false};
};

}  // namespace sherpaonnx
