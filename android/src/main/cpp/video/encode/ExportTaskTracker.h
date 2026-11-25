#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>

namespace sherpa_onnx {
namespace video {

/**
 * Bookkeeping of the iOS background export (G5): which export has which
 * continued-processing task, and whether the export gate stays open. Plain C++
 * so the transitions are host tested; `VideoExportBackground.mm` only maps the
 * returned tokens to the system's `BGTask` objects.
 *
 * Every transition runs under one lock, and the gate sink is called under it,
 * so the gate always reflects the last transition. An entry goes
 * pending -> launched -> completed; a task is completed (by `End` or `Expire`)
 * exactly once, and a GPU task is counted once and uncounted once.
 */
class ExportTaskTracker {
 public:
  /** Receives the gate state (`active || gpuTasks > 0`) after every transition. */
  using GateSink = std::function<void(bool open)>;

  explicit ExportTaskTracker(GateSink sink = nullptr) : sink_(std::move(sink)) {}

  /** The app's active state (UIApplication). */
  void SetActive(bool active) {
    std::lock_guard<std::mutex> lock(mu_);
    active_ = active;
    Notify();
  }

  /**
   * The export `operationId` asked for a task named `identifier` (`gpu`: the
   * request asks for GPU resources). Returns the entry's token. An earlier
   * entry of the same export is dropped; `replaced` gets its token when its
   * task was running and the caller must still complete it (0 otherwise).
   */
  uint64_t Begin(const std::string& operationId, const std::string& identifier, bool gpu,
                 uint64_t* replaced) {
    std::lock_guard<std::mutex> lock(mu_);
    uint64_t toComplete = 0;
    auto old = byOp_.find(operationId);
    if (old != byOp_.end()) {
      if (Drop(old->second)) toComplete = old->second;
      byOp_.erase(old);
    }
    if (replaced != nullptr) *replaced = toComplete;
    const uint64_t token = ++next_;
    Entry& e = entries_[token];
    e.identifier = identifier;
    e.gpu = gpu;
    byOp_[operationId] = token;
    Notify();
    return token;
  }

  /**
   * The system launched a task named `identifier`. Returns the token of the
   * oldest export still waiting for that identifier, or 0: nothing waits for
   * it (its export ended or never asked), and the caller completes the task
   * at once.
   */
  uint64_t Launch(const std::string& identifier) {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& kv : entries_) {  // ordered by token: the oldest first
      Entry& e = kv.second;
      if (e.state == State::Pending && e.identifier == identifier) {
        e.state = State::Launched;
        if (e.gpu) ++gpuTasks_;
        Notify();
        return kv.first;
      }
    }
    return 0;
  }

  /**
   * The system takes the task `token` back. True when the caller must complete
   * the task now (it was running and nobody completed it yet). The export
   * pauses again until the app is active.
   */
  bool Expire(uint64_t token) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = entries_.find(token);
    if (it == entries_.end() || it->second.state != State::Launched) return false;
    Entry& e = it->second;
    e.state = State::Completed;
    if (e.gpu) --gpuTasks_;
    Notify();
    return true;
  }

  /**
   * The export ended. Returns the token of its task when the caller must
   * complete it (it was running and had not expired), 0 otherwise. A request
   * still pending is dropped: its launch finds nothing waiting and completes
   * at once.
   */
  uint64_t End(const std::string& operationId) {
    std::lock_guard<std::mutex> lock(mu_);
    auto op = byOp_.find(operationId);
    if (op == byOp_.end()) return 0;
    const uint64_t token = op->second;
    byOp_.erase(op);
    const bool complete = Drop(token);
    Notify();
    return complete ? token : 0;
  }

  /** The token of the export's running task (progress goes there), or 0. */
  uint64_t RunningTask(const std::string& operationId) const {
    std::lock_guard<std::mutex> lock(mu_);
    auto op = byOp_.find(operationId);
    if (op == byOp_.end()) return 0;
    auto it = entries_.find(op->second);
    return it != entries_.end() && it->second.state == State::Launched ? op->second : 0;
  }

  int gpuTasks() const {
    std::lock_guard<std::mutex> lock(mu_);
    return gpuTasks_;
  }
  bool gateOpen() const {
    std::lock_guard<std::mutex> lock(mu_);
    return active_ || gpuTasks_ > 0;
  }

 private:
  enum class State { Pending, Launched, Completed };
  struct Entry {
    std::string identifier;
    bool gpu = false;
    State state = State::Pending;
  };

  /** Removes the entry; true when its task ran and still needs completing. */
  bool Drop(uint64_t token) {
    auto it = entries_.find(token);
    if (it == entries_.end()) return false;
    const bool complete = it->second.state == State::Launched;
    if (complete && it->second.gpu) --gpuTasks_;
    entries_.erase(it);
    return complete;
  }

  void Notify() {
    if (sink_) sink_(active_ || gpuTasks_ > 0);
  }

  mutable std::mutex mu_;
  GateSink sink_;
  bool active_ = true;
  int gpuTasks_ = 0;
  uint64_t next_ = 0;
  std::map<uint64_t, Entry> entries_;
  std::map<std::string, uint64_t> byOp_;
};

}  // namespace video
}  // namespace sherpa_onnx
