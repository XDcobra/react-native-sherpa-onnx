/**
 * SoStartReservations.h
 *
 * The start-versus-quiesce rule of the live pipelines of an engine instance (header-only). Only
 * the iOS bridges include it (ios/livePipeline/SoInstancePipelines.h); Android has no C++ copy:
 * the Kotlin InstancePipelines implements the same reserve / commit / revoke operations.
 * Why two: the Android live starts are Kotlin and have no native state to guard, so a C++ copy
 * would only add JNI round-trips to every start. Parity is guarded by liveStartReservationOrder.test.ts
 * and InstancePipelinesReservationTest; see docs/engine-lifecycle.md.
 *
 * A destroy or re-init of an instance stops its live pipeline ("quiesce") and then waits for the
 * leases of the engine to end. A pipeline start that is still on its way (it has leased the engine
 * or its buffers, but its worker is not registered yet) is invisible to that stop, so it would run
 * on, hold its leases and make the re-init wait for it. The rule that closes the gap, the same in
 * every module:
 *
 *   1. A start first reserve()s the instance, before it leases anything.
 *   2. It leases the engines and buffers. A slot that is closing refuses the lease: the start
 *      answers the instance code and the reservation is dropped.
 *   3. It starts and registers its worker, and records it as the pipeline of the instance.
 *   4. It commits: false means a quiesce ran after the reservation and may have missed the worker,
 *      so the start stops its own worker and answers the instance code.
 *
 * The quiesce calls revoke(instance) before it looks for the tracked pipeline. A commit that is
 * still valid therefore happened before the revoke, so the worker was registered and tracked
 * before the quiesce looked at the tracker and the quiesce stops it; a commit that is not valid
 * stops itself. Either way no pipeline survives a quiesce that began after its start did.
 */

#ifndef SHERPA_ONNX_SO_START_RESERVATIONS_H
#define SHERPA_ONNX_SO_START_RESERVATIONS_H

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace sherpaonnx {

// Each module captures the process epoch before it can queue a start. Its completion
// watchers inherit that epoch, even when registration happens after invalidate().
class SoPipelineEpoch {
 public:
  static uint64_t current() noexcept { return epoch_.load(); }
  static void invalidate() noexcept { ++epoch_; }
  static bool expired(uint64_t epoch) noexcept { return epoch != current(); }

 private:
  inline static std::atomic<uint64_t> epoch_{0};
};

class SoStartReservations {
 public:
  using Token = uint64_t;

  /** A start announces itself for `instanceId`; the token identifies its reservation. */
  Token reserve(const std::string& instanceId) {
    std::lock_guard<std::mutex> lock(mutex_);
    const Token token = ++last_;
    open_[instanceId].insert(token);
    return token;
  }

  /**
   * Ends the reservation `token` of `instanceId`. True when it was still valid (no quiesce
   * revoked it meanwhile); false when it was revoked. Releasing an unknown token is false.
   */
  bool release(const std::string& instanceId, Token token) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = open_.find(instanceId);
    if (it == open_.end()) return false;
    const bool valid = it->second.erase(token) > 0;
    if (it->second.empty()) open_.erase(it);
    return valid;
  }

  /** The quiesce of `instanceId`: every reservation that is still open becomes invalid. */
  size_t revoke(const std::string& instanceId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = open_.find(instanceId);
    if (it == open_.end()) return 0;
    const size_t revoked = it->second.size();
    open_.erase(it);
    return revoked;
  }

  /** Open reservations of `instanceId` (diagnostics and tests). */
  size_t openCount(const std::string& instanceId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = open_.find(instanceId);
    return it == open_.end() ? 0 : it->second.size();
  }

 private:
  std::mutex mutex_;
  Token last_ = 0;
  std::unordered_map<std::string, std::unordered_set<Token>> open_;
};

/**
 * The pipeline of each engine instance plus the reservations of the starts on their way: the
 * platform-neutral half of the iOS SoInstancePipelines (the worker registry and the stopping stay
 * there). A start does `auto r = tracker.reserve(id)`, leases, starts its worker and calls
 * `r.commit(pipelineId)`; a quiesce calls `quiesceTarget(id)` and stops the pipeline it returns.
 */
class SoPipelineTracker {
 public:
  /** The reservation of one start (RAII: dropped when the start returns early). */
  class Reservation {
   public:
    Reservation() = default;
    Reservation(Reservation&& other) noexcept
        : owner_(other.owner_), instanceId_(std::move(other.instanceId_)), token_(other.token_) {
      other.owner_ = nullptr;
    }
    Reservation& operator=(Reservation&& other) noexcept {
      if (this != &other) {
        drop();
        owner_ = other.owner_;
        instanceId_ = std::move(other.instanceId_);
        token_ = other.token_;
        other.owner_ = nullptr;
      }
      return *this;
    }
    Reservation(const Reservation&) = delete;
    Reservation& operator=(const Reservation&) = delete;
    ~Reservation() { drop(); }

    /**
     * Records `pipelineId` (its worker is registered) as the pipeline of the instance. False when
     * a quiesce ran since the reservation and may have missed the worker: the pipeline is not
     * tracked, and the caller stops its worker and answers the instance code.
     */
    bool commit(const std::string& pipelineId) {
      if (owner_ == nullptr) return false;
      SoPipelineTracker* owner = owner_;
      owner_ = nullptr;
      // Tracked first, released second: a revoke that comes after the release sees the tracked
      // pipeline; one that came before makes the release fail and the pipeline is untracked again.
      owner->track(instanceId_, pipelineId);
      if (owner->reservations_.release(instanceId_, token_)) return true;
      owner->untrack(instanceId_, pipelineId);
      return false;
    }

   private:
    friend class SoPipelineTracker;
    Reservation(SoPipelineTracker* owner, std::string instanceId, SoStartReservations::Token token)
        : owner_(owner), instanceId_(std::move(instanceId)), token_(token) {}
    void drop() {
      if (owner_ != nullptr) owner_->reservations_.release(instanceId_, token_);
      owner_ = nullptr;
    }

    SoPipelineTracker* owner_ = nullptr;
    std::string instanceId_;
    SoStartReservations::Token token_ = 0;
  };

  /** A start announces itself (first step of a migrated start, before any lease). */
  Reservation reserve(const std::string& instanceId) {
    return Reservation(this, instanceId, reservations_.reserve(instanceId));
  }

  /** Remembers `pipelineId` as the live pipeline of `instanceId`. */
  void track(const std::string& instanceId, const std::string& pipelineId) {
    std::lock_guard<std::mutex> lock(mutex_);
    active_[instanceId] = pipelineId;
  }

  /** Forgets `pipelineId` when it is still the one of `instanceId`. */
  void untrack(const std::string& instanceId, const std::string& pipelineId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = active_.find(instanceId);
    if (it != active_.end() && it->second == pipelineId) active_.erase(it);
  }

  /** The tracked pipeline of `instanceId`, or an empty string. */
  std::string activeId(const std::string& instanceId) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = active_.find(instanceId);
    return it == active_.end() ? std::string() : it->second;
  }

  /**
   * The first step of a quiesce (destroy / re-init): revokes the starts that are on their way,
   * then returns the tracked pipeline to stop (empty when none). The order is the rule.
   *
   * The returned id can be stale: a pipeline that ended on its own (end of input, an error) stays
   * tracked until its completion handler untracks it, so a quiesce in that window gets the id of a
   * pipeline that is already gone. Stopping an id that is no longer registered is a no-op, and
   * pipeline ids are never reused, so a stale id can never stop a different (later) pipeline.
   */
  std::string quiesceTarget(const std::string& instanceId) {
    reservations_.revoke(instanceId);
    return activeId(instanceId);
  }

  size_t openReservations(const std::string& instanceId) { return reservations_.openCount(instanceId); }

 private:
  std::mutex mutex_;
  std::unordered_map<std::string, std::string> active_;
  SoStartReservations reservations_;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_START_RESERVATIONS_H
