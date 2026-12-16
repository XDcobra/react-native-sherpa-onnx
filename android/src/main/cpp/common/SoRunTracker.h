/**
 * SoRunTracker.h
 *
 * The cancellable offline runs of each engine instance, so a destroy or a re-init (the registry's
 * quiesce step) can cancel them (template v2.5): a run registers here BEFORE it leases the engine,
 * so a quiesce that closes the engine (the lease then fails) has always seen every run that holds,
 * or is about to hold, a lease. A cancelled run ends through its cancel hook with the module's
 * `<MOD>_CANCELLED`; the flag is per run and never cleared, so a cancel cannot be wiped by a run
 * that has not started yet. Header-only and thread safe.
 */

#ifndef SHERPA_ONNX_SO_RUN_TRACKER_H
#define SHERPA_ONNX_SO_RUN_TRACKER_H

#include "SoCancel.h"

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sherpaonnx {
namespace so_run {

/** One run: the flag its cancel hook reads. */
struct Run {
  std::atomic<bool> stopped{false};
  /** The operation id of the run (a cancel by operation id finds it), "" when it has none. */
  std::string operationId;

  bool IsStopped() const { return stopped.load(std::memory_order_acquire); }

  /**
   * Stops the run: its flag is set, the linked token is cancelled, and a run that is still queued
   * (it has not called TryStart yet) and has a queued-stop hook is ended at once through that hook.
   */
  void Stop() {
    stopped.store(true, std::memory_order_release);
    cancel::TokenPtr token;
    std::function<void()> queuedStop;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      token = linked_;
      queuedStop = queuedStop_;
    }
    if (token) token->Cancel();
    if (queuedStop && !started_.exchange(true, std::memory_order_acq_rel)) queuedStop();
  }

  /**
   * Links the cancel token of the run's operation id (common/SoCancel.h), for a native loop that
   * only reads that token: a stop cancels it too, also one that came before this call.
   */
  void Link(cancel::TokenPtr token) {
    std::lock_guard<std::mutex> lock(mutex_);
    linked_ = std::move(token);
    if (linked_ && IsStopped()) linked_->Cancel();
  }

  /**
   * For a run that waits in a queue behind other runs of its instance: `fn` ends it at once (it
   * rejects the run's promise and frees what the run holds) when a stop reaches it before it
   * started, so a queued run does not wait for the runs ahead of it to be told it is cancelled.
   * Set once, right after Begin.
   */
  void SetQueuedStop(std::function<void()> fn) {
    std::lock_guard<std::mutex> lock(mutex_);
    queuedStop_ = std::move(fn);
  }

  /**
   * The run reached the head of its queue. False when a stop ended it through the queued-stop hook
   * first: the run must then do nothing (the hook already settled it and freed what it held).
   */
  bool TryStart() { return !started_.exchange(true, std::memory_order_acq_rel); }

 private:
  std::mutex mutex_;
  cancel::TokenPtr linked_;
  std::function<void()> queuedStop_;
  std::atomic<bool> started_{false};
};

using RunPtr = std::shared_ptr<Run>;

class Tracker {
 public:
  /** Registers a run of `instanceId`; the caller leases the engine after this. */
  RunPtr Begin(const std::string& instanceId, const std::string& operationId = std::string()) {
    auto run = std::make_shared<Run>();
    run->operationId = operationId;
    std::lock_guard<std::mutex> lock(mutex_);
    runs_[instanceId].push_back(run);
    return run;
  }

  /** Ends the registration of `run`. */
  void End(const std::string& instanceId, const RunPtr& run) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = runs_.find(instanceId);
    if (it == runs_.end()) return;
    auto& list = it->second;
    list.erase(std::remove(list.begin(), list.end(), run), list.end());
    if (list.empty()) runs_.erase(it);
  }

  /** Cancels every registered run of `instanceId` (the quiesce step, and a user cancel). */
  void StopAll(const std::string& instanceId) {
    std::vector<RunPtr> toStop;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = runs_.find(instanceId);
      if (it != runs_.end()) toStop = it->second;
    }
    for (const auto& run : toStop) run->Stop();
  }

  /** Cancels every registered run with this operation id (a cancel by operation id). */
  void StopOperation(const std::string& operationId) {
    if (operationId.empty()) return;
    std::vector<RunPtr> toStop;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (auto& entry : runs_) {
        for (const auto& run : entry.second) {
          if (run->operationId == operationId) toStop.push_back(run);
        }
      }
    }
    for (const auto& run : toStop) run->Stop();
  }

  /** A per-instance cancel must also match the operation id, even if other instances reuse it. */
  void StopOperation(const std::string& instanceId, const std::string& operationId) {
    if (operationId.empty()) return;
    std::vector<RunPtr> toStop;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = runs_.find(instanceId);
      if (it == runs_.end()) return;
      for (const auto& run : it->second) {
        if (run->operationId == operationId) toStop.push_back(run);
      }
    }
    for (const auto& run : toStop) run->Stop();
  }

  /** Cancels every registered run of every instance (module shutdown). */
  void StopEverything() {
    std::vector<RunPtr> toStop;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (auto& entry : runs_) toStop.insert(toStop.end(), entry.second.begin(), entry.second.end());
    }
    for (const auto& run : toStop) run->Stop();
  }

  /** Registered runs of `instanceId` (tests). */
  size_t Count(const std::string& instanceId) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = runs_.find(instanceId);
    return it == runs_.end() ? 0 : it->second.size();
  }

 private:
  mutable std::mutex mutex_;
  std::unordered_map<std::string, std::vector<RunPtr>> runs_;
};

/** A run registration that ends with its scope (a run lives on a bridge block or a handle). */
class RunGuard {
 public:
  RunGuard(Tracker& tracker, const std::string& instanceId, const std::string& operationId = std::string())
      : tracker_(&tracker), instanceId_(instanceId), run_(tracker.Begin(instanceId, operationId)) {}
  ~RunGuard() { tracker_->End(instanceId_, run_); }
  RunGuard(const RunGuard&) = delete;
  RunGuard& operator=(const RunGuard&) = delete;

  const RunPtr& run() const { return run_; }
  bool IsStopped() const { return run_->IsStopped(); }
  void Link(cancel::TokenPtr token) const { run_->Link(std::move(token)); }

 private:
  Tracker* tracker_;
  std::string instanceId_;
  RunPtr run_;
};

}  // namespace so_run
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_RUN_TRACKER_H
