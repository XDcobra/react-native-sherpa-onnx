#ifndef SHERPA_ONNX_SPEAKER_EMBEDDING_CANCEL_H
#define SHERPA_ONNX_SPEAKER_EMBEDDING_CANCEL_H

// Cancel plumbing for speaker-embedding extraction. Header-only and free of
// the sherpa-onnx C API so host tests can cover it.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace sherpaonnx::speaker_embedding {

/** One operation's cancel flag, checked at the checkpoints of a compute. */
class CancelToken {
 public:
  void Cancel() { flag_.store(true, std::memory_order_release); }
  bool IsCancelled() const { return flag_.load(std::memory_order_acquire); }

 private:
  std::atomic<bool> flag_{false};
};

/**
 * Process-wide map from the JS operation id to its token. `Cancel` for an id
 * that is not registered yet is remembered (bounded) and applied by the next
 * `Begin` of that id, so a cancel that overtakes its operation still wins.
 */
class CancelRegistry {
 public:
  static constexpr size_t kMaxPending = 32;

  static CancelRegistry& Instance() {
    static CancelRegistry registry;
    return registry;
  }

  std::shared_ptr<CancelToken> Begin(const std::string& id) {
    auto token = std::make_shared<CancelToken>();
    if (id.empty()) return token;
    std::lock_guard<std::mutex> lock(mu_);
    auto pending = std::find(pending_.begin(), pending_.end(), id);
    if (pending != pending_.end()) {
      pending_.erase(pending);
      token->Cancel();
    }
    active_[id] = token;
    return token;
  }

  void End(const std::string& id) {
    if (id.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    active_.erase(id);
  }

  void Cancel(const std::string& id) {
    if (id.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = active_.find(id);
    if (it != active_.end()) {
      it->second->Cancel();
      return;
    }
    if (std::find(pending_.begin(), pending_.end(), id) == pending_.end()) {
      pending_.push_back(id);
      if (pending_.size() > kMaxPending) pending_.pop_front();
    }
  }

  size_t ActiveCountForTest() const {
    std::lock_guard<std::mutex> lock(mu_);
    return active_.size();
  }

 private:
  mutable std::mutex mu_;
  std::unordered_map<std::string, std::shared_ptr<CancelToken>> active_;
  std::deque<std::string> pending_;
};

/** Registers an id for the lifetime of the scope. */
class ScopedOperation {
 public:
  explicit ScopedOperation(const std::string& id)
      : id_(id), token_(CancelRegistry::Instance().Begin(id)) {}
  ~ScopedOperation() { CancelRegistry::Instance().End(id_); }
  ScopedOperation(const ScopedOperation&) = delete;
  ScopedOperation& operator=(const ScopedOperation&) = delete;

  const CancelToken* token() const { return token_.get(); }

 private:
  std::string id_;
  std::shared_ptr<CancelToken> token_;
};

/**
 * Feeds `[start, end)` to `feed(offset, count)` in chunks of at most
 * `chunk` samples, checking `cancel` before each chunk. Returns false when
 * it stopped because of the cancel. The model run itself is not interruptible;
 * feature extraction happens while the waveform is fed, so chunking is where
 * a long input can stop early.
 */
template <typename Feed>
bool FeedInChunks(int32_t start, int32_t end, int32_t chunk,
                  const CancelToken* cancel, Feed&& feed) {
  if (chunk <= 0) chunk = end - start;
  for (int32_t pos = start; pos < end;) {
    if (cancel != nullptr && cancel->IsCancelled()) return false;
    const int32_t n = std::min(chunk, end - pos);
    feed(pos, n);
    pos += n;
  }
  return true;
}

}  // namespace sherpaonnx::speaker_embedding

#endif  // SHERPA_ONNX_SPEAKER_EMBEDDING_CANCEL_H
