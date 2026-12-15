/**
 * OcrRunTracker.h
 *
 * The recognize runs of each OCR instance, so a destroy or a re-init (the registry's quiesce step)
 * can stop them: a run registers here BEFORE it leases the engine, so a quiesce that closes the
 * engine (the lease then fails) has always seen every run that holds, or is about to hold, a
 * lease. A stopped run ends through its cancel hook (OCR_CANCELLED). Header-only and thread safe.
 */

#ifndef SHERPA_ONNX_OCR_RUN_TRACKER_H
#define SHERPA_ONNX_OCR_RUN_TRACKER_H

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpa_onnx {
namespace ocr {

/** One recognize run: the flag its cancel hook reads. */
struct OcrRun {
  std::atomic<bool> stopped{false};
  bool IsStopped() const { return stopped.load(std::memory_order_acquire); }
};

using OcrRunPtr = std::shared_ptr<OcrRun>;

class OcrRunTracker {
 public:
  /** Registers a run of `instanceId`; the caller leases the engine after this. */
  OcrRunPtr Begin(const std::string& instanceId) {
    auto run = std::make_shared<OcrRun>();
    std::lock_guard<std::mutex> lock(mutex_);
    runs_[instanceId].push_back(run);
    return run;
  }

  /** Ends the registration of `run`. */
  void End(const std::string& instanceId, const OcrRunPtr& run) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = runs_.find(instanceId);
    if (it == runs_.end()) return;
    auto& list = it->second;
    list.erase(std::remove(list.begin(), list.end(), run), list.end());
    if (list.empty()) runs_.erase(it);
  }

  /** Stops every registered run of `instanceId` (the quiesce step of a destroy or re-init). */
  void StopAll(const std::string& instanceId) {
    std::vector<OcrRunPtr> toStop;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = runs_.find(instanceId);
      if (it != runs_.end()) toStop = it->second;
    }
    for (const auto& run : toStop) run->stopped.store(true, std::memory_order_release);
  }

  /** Stops every registered run of every instance (module shutdown). */
  void StopEverything() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& entry : runs_) {
      for (const auto& run : entry.second) run->stopped.store(true, std::memory_order_release);
    }
  }

  /** Registered runs of `instanceId` (tests). */
  size_t Count(const std::string& instanceId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = runs_.find(instanceId);
    return it == runs_.end() ? 0 : it->second.size();
  }

 private:
  mutable std::mutex mutex_;
  std::unordered_map<std::string, std::vector<OcrRunPtr>> runs_;
};

/** The process-wide tracker (never destroyed: a late native thread stays safe). */
inline OcrRunTracker& OcrRuns() {
  static auto* tracker = new OcrRunTracker;
  return *tracker;
}

}  // namespace ocr
}  // namespace sherpa_onnx

#endif  // SHERPA_ONNX_OCR_RUN_TRACKER_H
