/**
 * SoEngineRegistry.h
 *
 * The one instance registry of the engines, for both platforms: instance id -> engine, with
 * leases. Every use of an engine (a run, a query, a live pipeline, a destroy) holds a lease for
 * as long as it touches the engine; release() is only ever called on an engine nobody leases.
 * Header-only.
 *
 * acquire(id) gives an RAII lease, or none (and why: kInvalidId for a blank id, kNotFound for an
 * id that is unknown, destroyed, registered but uninitialized, or closing).
 *
 * reinit(id, load, quiesce) - the caller has already resolved the whole config (a resolve error
 * never reaches the registry, so it leaves the old engine untouched). Order:
 *   1. another init of the id runs -> kBusy at once (per-id in-progress flag);
 *   2. the slot is marked closing: new leases fail;
 *   3. `quiesce()` runs (outside every lock): the bridge stops the live pipeline of the id;
 *   4. the leases drain, and the deferred releases of destroyed ids of this registry end (one
 *      condition variable, one shared deadline of at most kSoEngineDrainTimeout). Recheck after
 *      acquiring the load mutex, before taking the old engine. On timeout nothing is released
 *      or loaded, the slot opens again and the old engine stays usable -> kBusy;
 *   5. the old engine is released (release first, then load: a second copy of a large model
 *      next to the old one would double the peak memory a low-RAM phone has to hold);
 *   6. `load(Engine&)` runs under the feature load mutex: one model load at a time per feature
 *      (per registry), which bounds the peak RAM of parallel inits of one feature;
 *   7. success: the new engine is published -> kOk. Failure -> kLoadFailed: an id that was
 *      registered before stays registered but uninitialized (every use answers kNotFound), a
 *      failed first init leaves nothing behind. A later init of the id works.
 *
 * removeAll() detaches all ids without waiting for leases, including an id being reinitialized.
 * The last lease releases a leased engine. An init still running at shutdown releases what it
 * loaded and answers kNotFound. A reloaded module can reuse the process registry.
 *
 * remove(id, quiesce) - destroy, deferred-free: the id is gone at once (every new acquire is
 * kNotFound, a new init of the id starts a fresh slot), `quiesce()` stops the live pipeline of
 * the id, and the engine is released when the last lease ends - at once when nobody leases it.
 * A release that has not ended is "pending" - the one of a destroyed id, the one of the old
 * engine of a reinit (step 5), the one of an engine discarded by a destroy / shutdown during its
 * init and the ones of removeAll: an init / reinit of this registry waits for the pending releases
 * (bounded, step 4 above) before admitting a load. A destroy can still start after admission.
 * No drain wait and never kBusy: a destroy answers immediately, also during a held lease or a
 * running init of the id (that init's engine is released when it finishes and its reinit
 * answers kNotFound). Module shutdown follows the same deferred-release rule.
 *
 * Engine requirements: default constructible and `void release()`. The registry outlives every
 * lease (a module-level registry).
 */

#ifndef SHERPA_ONNX_SO_ENGINE_REGISTRY_H
#define SHERPA_ONNX_SO_ENGINE_REGISTRY_H

#include "../SoReleaseNoThrow.h"
#include "init/SoInitError.h"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sherpaonnx {

enum class SoRegistryStatus {
  kOk,
  kInvalidId,   // blank id
  kNotFound,    // unknown, destroyed, uninitialized or closing (also: destroyed while its init ran)
  kBusy,        // another init of the id runs, or the leases did not drain in time (reinit only)
  kLoadFailed,  // load() returned false (the id is uninitialized, or gone after a first init)
};

/**
 * How long reinit waits for running uses to end. A lease covers one native call,
 * offline run or pipeline. A re-init stops the pipeline before waiting and answers busy if a
 * use outlasts the deadline. Destroy and shutdown never wait for leases.
 */
inline constexpr std::chrono::milliseconds kSoEngineDrainTimeout{10000};

/** The no-op quiesce (no live pipeline to stop). */
struct SoNoQuiesce {
  void operator()() const {}
};

template <class Engine>
class SoEngineRegistry;

/** One registered id. */
template <class Engine>
struct SoEngineSlot {
  std::shared_ptr<Engine> engine;
  int leases = 0;
  /** No new lease (a reinit / destroy is draining or loading). */
  bool closing = false;
  /** An init of the id runs: a second init is busy. */
  bool operation = false;
  /** The registry generation the init of this slot started in (see removeAll). */
  uint64_t generation = 0;
  /** Destroyed: the slot left the map; its engine is released when the last lease ends. */
  bool removed = false;
  /** The engine of a destroyed slot that still has leases. */
  std::shared_ptr<Engine> deferred;
};


/** An RAII lease on an engine: while it lives, the engine is neither released nor replaced. */
template <class Engine>
class SoEngineLease {
 public:
  SoEngineLease() = default;
  SoEngineLease(const SoEngineLease&) = delete;
  SoEngineLease& operator=(const SoEngineLease&) = delete;
  SoEngineLease(SoEngineLease&& o) noexcept { *this = std::move(o); }
  SoEngineLease& operator=(SoEngineLease&& o) noexcept {
    if (this != &o) {
      reset();
      registry_ = o.registry_;
      slot_ = std::move(o.slot_);
      engine_ = std::move(o.engine_);
      o.registry_ = nullptr;
    }
    return *this;
  }
  ~SoEngineLease() { reset(); }

  explicit operator bool() const { return engine_ != nullptr; }
  Engine* get() const { return engine_.get(); }
  Engine* operator->() const { return engine_.get(); }
  Engine& operator*() const { return *engine_; }

  /** Ends the lease early (a drain waiting on it may go on). */
  void reset();

 private:
  friend class SoEngineRegistry<Engine>;
  SoEngineRegistry<Engine>* registry_ = nullptr;
  std::shared_ptr<SoEngineSlot<Engine>> slot_;
  std::shared_ptr<Engine> engine_;
};

template <class Engine>
class SoEngineRegistry {
 public:
  using Lease = SoEngineLease<Engine>;

  explicit SoEngineRegistry(std::chrono::milliseconds drainTimeout = kSoEngineDrainTimeout)
      : drainTimeout_(drainTimeout) {}
  SoEngineRegistry(const SoEngineRegistry&) = delete;
  SoEngineRegistry& operator=(const SoEngineRegistry&) = delete;

  /** A lease on the engine of `id`; an empty one (and `*status`) when there is no usable engine. */
  Lease acquire(const std::string& id, SoRegistryStatus* status = nullptr) {
    Lease lease;
    SoRegistryStatus s = SoRegistryStatus::kNotFound;
    if (SoCheckInstanceId(id).failed()) {
      s = SoRegistryStatus::kInvalidId;
    } else {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = map_.find(id);
      if (it != map_.end() && !it->second->closing && !it->second->removed && it->second->engine) {
        ++it->second->leases;
        lease.registry_ = this;
        lease.slot_ = it->second;
        lease.engine_ = it->second->engine;
        s = SoRegistryStatus::kOk;
      }
    }
    if (status) *status = s;
    return lease;
  }

  /** Release first, then load (see the file comment). `load(Engine&)` returns true when it loaded. */
  template <class Load, class Quiesce = SoNoQuiesce>
  SoRegistryStatus reinit(const std::string& id, Load&& load, Quiesce&& quiesce = Quiesce()) {
    if (SoCheckInstanceId(id).failed()) return SoRegistryStatus::kInvalidId;
    std::shared_ptr<Slot> slot;
    bool existed = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto it = map_.find(id);
      existed = it != map_.end();
      // Allocate before inserting so an allocation failure never leaves a null slot.
      if (!existed) it = map_.emplace(id, std::make_shared<Slot>()).first;
      const auto& entry = it->second;
      if (entry->operation) return SoRegistryStatus::kBusy;
      entry->operation = true;
      entry->closing = true;
      entry->generation = generation_;
      slot = entry;
    }
    // Serialize admission, release of our old engine, load and publication or discard.
    std::unique_lock<std::mutex> loadLock(loadMutex_, std::defer_lock);
    std::shared_ptr<Engine> old;
    if (!closeAndDrain(slot, quiesce, loadLock, &old)) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (slot->removed) return SoRegistryStatus::kNotFound;
      if (!existed) {  // a first init that timed out leaves no empty slot behind
        const auto it = map_.find(id);
        if (it != map_.end() && it->second == slot && !slot->operation && !slot->engine) map_.erase(it);
      }
      return SoRegistryStatus::kBusy;
    }
    if (old) {
      // Counted as pending by closeAndDrain (same lock as the drain check), like a destroy's
      // release: a load of another id waits for it, so the old model never overlaps the next one.
      PendingReleaseEnd end(this);  // also when release() throws
      try {
        old->release();
      } catch (...) {
        finishLoad(id, slot, existed, nullptr);  // the slot opens again (uninitialized)
        throw;
      }
      old.reset();
    }

    std::shared_ptr<Engine> candidate;
    bool ok = false;
    try {
      candidate = std::make_shared<Engine>();
      ok = load(*candidate);
    } catch (...) {
      // A throwing release must not skip finishLoad: the slot is always reopened.
      if (candidate) SoReleaseNoThrow([&] { candidate->release(); });
      finishLoad(id, slot, existed, nullptr);
      throw;
    }
    if (!ok) {
      // The load failure remains the answer, even when cleanup fails.
      SoReleaseNoThrow([&] { candidate->release(); });
      candidate.reset();
    }
    if (!finishLoad(id, slot, existed, std::move(candidate))) return SoRegistryStatus::kNotFound;
    return ok ? SoRegistryStatus::kOk : SoRegistryStatus::kLoadFailed;
  }

  /**
   * Destroy, deferred-free (see the file comment): kNotFound for an unknown id, otherwise kOk at
   * once. The engine is released here when nobody leases it, else by the last lease that ends.
   */
  template <class Quiesce = SoNoQuiesce>
  SoRegistryStatus remove(const std::string& id, Quiesce&& quiesce = Quiesce()) {
    if (SoCheckInstanceId(id).failed()) return SoRegistryStatus::kInvalidId;
    std::shared_ptr<Engine> now;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = map_.find(id);
      if (it == map_.end()) return SoRegistryStatus::kNotFound;
      const std::shared_ptr<Slot> slot = it->second;
      map_.erase(it);
      slot->removed = true;
      slot->closing = true;
      if (slot->leases == 0) {
        now = std::move(slot->engine);
      } else {
        slot->deferred = std::move(slot->engine);
      }
      if (now || slot->deferred) ++pendingReleases_;  // a load of this registry waits for it
    }
    std::exception_ptr failure;
    try {
      quiesce();
    } catch (...) {
      failure = std::current_exception();
    }
    if (now) {
      PendingReleaseEnd end(this);  // also when release() throws
      now->release();
    }
    if (failure) std::rethrow_exception(failure);
    return SoRegistryStatus::kOk;
  }

  /** Detach every id at once. Only idle engines are released on the shutdown thread. */
  size_t removeAll() {
    size_t removed = 0;
    removeAll(removed);
    return removed;
  }

  /** Report the detached count even if a later release throws. */
  void removeAll(size_t& removed) {
    std::vector<std::shared_ptr<Engine>> released;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      released.reserve(map_.size());  // allocate before changing any slot
      removed = map_.size();
      ++generation_;
      for (auto& entry : map_) {
        auto& slot = *entry.second;
        slot.removed = slot.closing = true;
        if (!slot.engine) continue;
        ++pendingReleases_;
        if (slot.leases == 0) {
          released.push_back(std::move(slot.engine));
        } else {
          slot.deferred = std::move(slot.engine);
        }
      }
      map_.clear();
      drained_.notify_all();  // wake re-inits of detached slots
    }
    std::exception_ptr failure;
    for (auto& engine : released) {
      if (!engine) continue;
      PendingReleaseEnd end(this);  // also when release() throws
      // The guard reports the first failure with the registry name. Report every
      // later failure here without replacing the exception returned to the guard.
      if (failure) {
        SoReleaseNoThrow([&] { engine->release(); });
        continue;
      }
      try {
        engine->release();
      } catch (...) {
        failure = std::current_exception();
      }
    }
    if (failure) std::rethrow_exception(failure);
  }

  /** True for an id with an engine or registered but uninitialized (tests, diagnostics). */
  bool registered(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return map_.find(id) != map_.end();
  }

 private:
  friend class SoEngineLease<Engine>;
  using Slot = SoEngineSlot<Engine>;

  /**
   * Runs `quiesce`, then waits for the leases of `slot` (closing already set) and for the
   * pending deferred releases of the registry, under one deadline. True with the old engine taken
   * out of the slot; false (busy) after the timeout, the slot open again and the engine left in
   * it.
   */
  template <class Quiesce>
  bool closeAndDrain(const std::shared_ptr<Slot>& slot, Quiesce& quiesce,
                     std::unique_lock<std::mutex>& loadLock, std::shared_ptr<Engine>* old) try {
    quiesce();
    const auto deadline = std::chrono::steady_clock::now() + drainTimeout_;
    std::unique_lock<std::mutex> lock(mutex_);
    auto drained = [&] {
      return drained_.wait_until(lock, deadline, [&] {
        return slot->removed || (slot->leases == 0 && pendingReleases_ == 0);
      }) && !slot->removed;
    };
    if (drained()) {
      // Never take loadMutex_ under mutex_. A destroy or shutdown can make a release
      // pending while we queue. Those releases and last leases need only mutex_;
      // a prior loader has finished its own releases before handing us loadMutex_.
      lock.unlock();
      loadLock.lock();
      lock.lock();
      if (drained()) {
        *old = std::move(slot->engine);
        if (*old) ++pendingReleases_;
        return true;
      }
    }
    if (!slot->removed) slot->closing = false;
    slot->operation = false;
    return false;
  } catch (...) {
    reopen(slot);
    throw;
  }

  void reopen(const std::shared_ptr<Slot>& slot) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!slot->removed) slot->closing = false;
    slot->operation = false;
  }

  /** False when the id was destroyed while its init ran: the loaded engine is released, not published. */
  bool finishLoad(const std::string& id, const std::shared_ptr<Slot>& slot, bool existed,
                  std::shared_ptr<Engine> loaded) {
    std::shared_ptr<Engine> discard;
    bool published = true;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      slot->operation = false;
      if (slot->removed || slot->generation != generation_) {
        // Destroyed, or the registry was shut down while this init ran: nothing is published.
        discard = std::move(loaded);
        if (discard) ++pendingReleases_;  // a load of this registry waits for it
        published = false;
        if (!slot->removed) {
          const auto it = map_.find(id);
          if (it != map_.end() && it->second == slot) map_.erase(it);
        }
      } else {
        slot->closing = false;
        if (loaded) {
          slot->engine = std::move(loaded);
        } else if (!existed) {
          const auto it = map_.find(id);
          if (it != map_.end() && it->second == slot) map_.erase(it);
        }
      }
    }
    if (discard) {
      PendingReleaseEnd end(this);
      // Keep the discarded init's kNotFound result even if its release fails.
      SoReleaseNoThrow([&] { discard->release(); });
    }
    return published;
  }

  void endLease(const std::shared_ptr<Slot>& slot) {
    std::shared_ptr<Engine> last;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (--slot->leases == 0 && slot->deferred) last = std::move(slot->deferred);
    }
    drained_.notify_all();
    if (last) {
      PendingReleaseEnd end(this);
      // The destroy already resolved. A release failure must not escape the lease destructor.
      SoReleaseNoThrow([&] { last->release(); });
    }
  }

  /** Ends one pending deferred release when it leaves scope. */
  struct PendingReleaseEnd {
    explicit PendingReleaseEnd(SoEngineRegistry* r) : registry(r) {}
    PendingReleaseEnd(const PendingReleaseEnd&) = delete;
    PendingReleaseEnd& operator=(const PendingReleaseEnd&) = delete;
    ~PendingReleaseEnd() { registry->finishPendingRelease(); }
    SoEngineRegistry* registry;
  };

  /** A deferred release ended: the loads that wait for it may go on. */
  void finishPendingRelease() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      --pendingReleases_;
    }
    drained_.notify_all();
  }

  const std::chrono::milliseconds drainTimeout_;
  mutable std::mutex mutex_;
  std::condition_variable drained_;
  /** One model load at a time per feature (see the file comment). */
  std::mutex loadMutex_;
  std::unordered_map<std::string, std::shared_ptr<Slot>> map_;
  /** Counts the shutdowns (removeAll): an init started before one does not publish after it. */
  uint64_t generation_ = 0;
  /** Releases of destroyed ids that have not ended (waiting for a lease, or running). */
  int pendingReleases_ = 0;
};

template <class Engine>
void SoEngineLease<Engine>::reset() {
  if (registry_ != nullptr && slot_) registry_->endLease(slot_);
  registry_ = nullptr;
  slot_.reset();
  engine_.reset();
}

/**
 * The SoInitError of a registry status: none for kOk, `loadError` (what the load reported) for
 * kLoadFailed. `module` names the engine in the message ("VAD").
 */
inline SoInitError SoRegistryError(SoRegistryStatus status, const std::string& module, const std::string& id,
                                   SoInitError loadError = {}) {
  switch (status) {
    case SoRegistryStatus::kInvalidId:
      return SoCheckInstanceId(id);
    case SoRegistryStatus::kNotFound:
      return SoInitError::Of(SoInitErrorKind::kInstance, "instanceId", SoInstanceNotFoundMessage(module, id));
    case SoRegistryStatus::kBusy:
      return SoInitError::Of(SoInitErrorKind::kBusy, "instanceId",
                             "the " + module + " instance '" + id +
                                 "' is busy: another init is running or a use or pending release did not "
                                 "end in time. Its engine is unchanged");
    case SoRegistryStatus::kLoadFailed:
      if (!loadError.failed()) loadError = SoInitError::Of(SoInitErrorKind::kLoad, "", module + " engine load failed");
      return loadError;
    case SoRegistryStatus::kOk:
      break;
  }
  return {};
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_ENGINE_REGISTRY_H
