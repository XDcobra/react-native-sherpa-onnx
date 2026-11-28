#pragma once

#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The per-process cache of a device probe (an encoder's or a decoder's colour
 * behaviour): a probe that worked is kept for the process; one that failed is
 * kept only for `failureTtl`, so a failure that was a one-off (a codec busy,
 * a surface not ready) does not decide the colour path for the rest of the
 * process, while a decoder that always fails is not probed on every export.
 * The probe runs outside the lock; two threads may probe the same key once.
 */
template <typename Report>
class ProbeCache {
 public:
  using Clock = std::function<std::chrono::steady_clock::time_point()>;

  explicit ProbeCache(std::chrono::milliseconds failureTtl = std::chrono::seconds(30),
                      Clock clock = [] { return std::chrono::steady_clock::now(); })
      : failureTtl_(failureTtl), clock_(std::move(clock)) {}

  /** The cached report for `key`, or `run()`'s; `failed(report)` tells a failure. */
  template <typename Run, typename Failed>
  Report GetOrRun(const std::string& key, Run&& run, Failed&& failed) {
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto it = entries_.find(key);
      if (it != entries_.end()) {
        if (!it->second.failed || clock_() < it->second.retryAt) return it->second.report;
        entries_.erase(it);
      }
    }
    Report report = run();
    Entry e;
    e.report = report;
    e.failed = failed(report);
    e.retryAt = clock_() + failureTtl_;
    std::lock_guard<std::mutex> lock(mu_);
    entries_[key] = std::move(e);
    return report;
  }

  void Clear() {
    std::lock_guard<std::mutex> lock(mu_);
    entries_.clear();
  }

 private:
  struct Entry {
    Report report;
    bool failed = false;
    std::chrono::steady_clock::time_point retryAt;
  };
  std::mutex mu_;
  std::map<std::string, Entry> entries_;
  std::chrono::milliseconds failureTtl_;
  Clock clock_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
