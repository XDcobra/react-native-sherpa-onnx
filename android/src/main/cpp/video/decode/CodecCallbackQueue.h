#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>

namespace sherpa_onnx {
namespace video {

/**
 * The buffers a decoder in callback mode (Android MediaCodec's asynchronous
 * mode) announced and the client has not taken yet.
 *
 * The codec calls the `On*` methods on its callback thread; the client takes
 * input slots and output buffers from here instead of asking the codec
 * (`dequeueInputBuffer` / `dequeueOutputBuffer`, a round trip to the codec's
 * thread on every call, also when nothing is there).
 *
 * After a codec flush the client calls `Clear`: every index announced before
 * is invalid. Callbacks the codec posted before the flush arrive before the
 * flush returns (they share the codec's callback thread), so `Clear` drops
 * them; two guards keep a late one harmless anyway: an output announced
 * before any input was queued since `Clear` cannot be a frame of this run and
 * is dropped, and an input slot is never listed twice.
 */
class CodecCallbackQueue {
 public:
  enum class Kind { Buffer, FormatChanged, Empty, Error };

  struct Output {
    int32_t index = -1;
    int64_t ptsUs = 0;
    uint32_t flags = 0;
    int32_t size = 0;
  };

  // --- The codec's callback thread ---------------------------------------

  void OnInput(int32_t index) {
    std::function<void()> wake;
    {
      std::lock_guard<std::mutex> lock(mu_);
      for (int32_t i : inputs_) {
        if (i == index) return;
      }
      inputs_.push_back(index);
      cv_.notify_all();
      wake = onInput_;
    }
    if (wake) wake();
  }

  /**
   * `fn` runs on the codec's callback thread whenever an input slot is
   * announced (outside the queue's lock; it must not block): a pump that
   * sleeps between rounds wakes to feed it. Set before the codec starts, or
   * clear with `nullptr`.
   */
  void SetInputListener(std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(mu_);
    onInput_ = std::move(fn);
  }

  void OnOutput(int32_t index, int64_t ptsUs, uint32_t flags, int32_t size) {
    std::lock_guard<std::mutex> lock(mu_);
    if (queuedSinceClear_ == 0) {
      ++droppedStale_;
      return;
    }
    Entry e;
    e.kind = Kind::Buffer;
    e.out.index = index;
    e.out.ptsUs = ptsUs;
    e.out.flags = flags;
    e.out.size = size;
    outputs_.push_back(e);
    cv_.notify_all();
  }

  /** In order with the buffers: the client reads the new format when it takes this. */
  void OnFormatChanged() {
    std::lock_guard<std::mutex> lock(mu_);
    Entry e;
    e.kind = Kind::FormatChanged;
    outputs_.push_back(e);
    cv_.notify_all();
  }

  void OnError(int32_t error, bool fatal) {
    std::lock_guard<std::mutex> lock(mu_);
    lastError_ = error;
    if (fatal) fatal_ = true;
    cv_.notify_all();
  }

  // --- The client ---------------------------------------------------------

  /** A free input slot, or -1 when none is announced within `timeoutUs`. */
  int32_t TakeInput(int64_t timeoutUs) {
    std::unique_lock<std::mutex> lock(mu_);
    if (inputs_.empty() && timeoutUs > 0 && !fatal_) {
      cv_.wait_for(lock, std::chrono::microseconds(timeoutUs),
                   [&] { return !inputs_.empty() || fatal_; });
    }
    if (inputs_.empty() || fatal_) return -1;
    const int32_t ix = inputs_.front();
    inputs_.pop_front();
    return ix;
  }

  /** The next announced output (a buffer or a format change), waiting up to `timeoutUs`. */
  Kind TakeOutput(int64_t timeoutUs, Output* out) {
    std::unique_lock<std::mutex> lock(mu_);
    if (outputs_.empty() && timeoutUs > 0 && !fatal_) {
      cv_.wait_for(lock, std::chrono::microseconds(timeoutUs),
                   [&] { return !outputs_.empty() || fatal_; });
    }
    if (!outputs_.empty()) {
      Entry e = outputs_.front();
      outputs_.pop_front();
      if (e.kind == Kind::Buffer && out != nullptr) *out = e.out;
      return e.kind;
    }
    return fatal_ ? Kind::Error : Kind::Empty;
  }

  /** Called before an input is queued to the codec (also an empty one or the end of stream). */
  void NoteQueued() {
    std::lock_guard<std::mutex> lock(mu_);
    ++queuedSinceClear_;
  }

  /** After a codec flush: what was announced before is invalid. */
  void Clear() {
    std::lock_guard<std::mutex> lock(mu_);
    inputs_.clear();
    outputs_.clear();
    queuedSinceClear_ = 0;
  }

  /** The last error the codec reported (0 none) and whether it was fatal. */
  int32_t lastError() const {
    std::lock_guard<std::mutex> lock(mu_);
    return lastError_;
  }
  bool fatal() const {
    std::lock_guard<std::mutex> lock(mu_);
    return fatal_;
  }
  /** Outputs dropped because they came before any input of the run (diagnostics, tests). */
  int64_t droppedStale() const {
    std::lock_guard<std::mutex> lock(mu_);
    return droppedStale_;
  }

 private:
  struct Entry {
    Kind kind = Kind::Buffer;
    Output out;
  };

  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<int32_t> inputs_;
  std::deque<Entry> outputs_;
  std::function<void()> onInput_;
  int64_t queuedSinceClear_ = 0;
  int64_t droppedStale_ = 0;
  int32_t lastError_ = 0;
  bool fatal_ = false;
};

}  // namespace video
}  // namespace sherpa_onnx
