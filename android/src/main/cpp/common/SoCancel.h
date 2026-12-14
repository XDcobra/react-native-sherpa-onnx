#pragma once

/**
 * The one cancel registry of the native operations that a JS operationId can stop (decode, save,
 * ingest, video extract, file copy, image create, TTS batch, OCR, speaker embedding, peaks,
 * archive extract). Both platforms register an operation here, run it against the token's atomic
 * flag, and `cancelX(operationId)` of every module ends in `Cancel`.
 *
 * - Register(id): the id is active until the matching Unregister. Registrations of one id share
 *   one token (counted), so a second registration cannot orphan the flag the first one runs on,
 *   and a registration of an id nothing uses starts with a fresh, not cancelled token.
 * - Cancel(id): an active id has its flag set. An id that is not registered is remembered (an
 *   "early cancel", bounded to kMaxEarlyPending and dropped after kEarlyTtl) and applies to the
 *   next Register of that id that asks for it (`Early::kHonour`: the call registers on a worker
 *   thread, so a cancel can overtake it). A caller that registers on the calling thread before
 *   it queues its work passes `Early::kIgnore`: a cancel that came before it belongs to an older
 *   operation of that id and is dropped, so a late cancel never stops a later run with the same id
 *   (resumable archive extraction reuses its id).
 * - Unregister(id) ends one registration; the id is gone with its last one.
 * - CancelGroup(g) cancels every active registration made with that group (a JS reload ends all
 *   decodes).
 *
 * Header-only, thread safe, free of the sherpa-onnx C API so host tests cover it.
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sherpaonnx {
namespace cancel {

/** One operation's cancel flag; the long native loops read `flag` directly. */
struct CancelToken {
  std::atomic<bool> flag{false};

  void Cancel() { flag.store(true, std::memory_order_release); }
  bool IsCancelled() const { return flag.load(std::memory_order_acquire); }
};

using TokenPtr = std::shared_ptr<CancelToken>;

/** Whether a Register applies a cancel that came before it. */
enum class Early { kHonour, kIgnore };

/** Operations that are ended together (`CancelGroup`). */
enum class Group : int { kNone = 0, kDecode = 1 };

class Registry {
 public:
  using Clock = std::function<std::chrono::steady_clock::time_point()>;

  static constexpr size_t kMaxEarlyPending = 64;
  static constexpr std::chrono::seconds kEarlyTtl{60};

  explicit Registry(Clock clock = [] { return std::chrono::steady_clock::now(); })
      : clock_(std::move(clock)) {}

  /** Never destroyed: a native thread that still cancels or unregisters at process exit is safe. */
  static Registry& Instance() {
    static auto* registry = new Registry;
    return *registry;
  }

  /**
   * An empty id gets a private token that no Cancel can reach. Registering an id that is already
   * active joins that registration: it shares the running token and keeps its group, whatever
   * `early` and `group` say (a pending cancel was consumed when the id became active, so there is
   * nothing left to honour or drop).
   */
  TokenPtr Register(const std::string& id, Early early, Group group = Group::kNone) {
    if (id.empty()) return std::make_shared<CancelToken>();
    std::lock_guard<std::mutex> lock(mu_);
    return RegisterLocked(id, early, group);
  }

  /**
   * Registers `id` only when it is not active (one atomic step); returns whether it did. A caller
   * that finds the id active leaves that registration to its owner.
   */
  bool RegisterIfAbsent(const std::string& id, Early early, Group group = Group::kNone) {
    if (id.empty()) return false;
    std::lock_guard<std::mutex> lock(mu_);
    if (active_.find(id) != active_.end()) return false;
    RegisterLocked(id, early, group);
    return true;
  }

  /** The token of an active id (no new registration), or null. */
  TokenPtr Lookup(const std::string& id) const {
    if (id.empty()) return nullptr;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = active_.find(id);
    return it == active_.end() ? nullptr : it->second.token;
  }

  /** Ends one registration of `id`; an id nothing registered is ignored. */
  void Unregister(const std::string& id) {
    if (id.empty()) return;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = active_.find(id);
    if (it == active_.end()) return;
    if (--it->second.refs <= 0) active_.erase(it);
  }

  /** Returns true when the id was active (its flag is set); otherwise the cancel is remembered. */
  bool Cancel(const std::string& id) {
    if (id.empty()) return false;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = active_.find(id);
    if (it != active_.end()) {
      it->second.token->Cancel();
      return true;
    }
    PrunePendingLocked();
    auto pending = FindPendingLocked(id);
    if (pending != pending_.end()) {
      pending->at = clock_();
    } else {
      pending_.push_back(Pending{id, clock_()});
      if (pending_.size() > kMaxEarlyPending) pending_.pop_front();
    }
    return false;
  }

  bool IsCancelled(const std::string& id) const {
    if (id.empty()) return false;
    std::lock_guard<std::mutex> lock(mu_);
    auto it = active_.find(id);
    return it != active_.end() && it->second.token->IsCancelled();
  }

  void CancelGroup(Group group) {
    if (group == Group::kNone) return;
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& kv : active_) {
      if (kv.second.group == group) kv.second.token->Cancel();
    }
  }

  size_t ActiveCountForTest() const {
    std::lock_guard<std::mutex> lock(mu_);
    return active_.size();
  }

  size_t PendingCountForTest() const {
    std::lock_guard<std::mutex> lock(mu_);
    return pending_.size();
  }

 private:
  TokenPtr RegisterLocked(const std::string& id, Early early, Group group) {
    auto it = active_.find(id);
    if (it != active_.end()) {
      ++it->second.refs;
      return it->second.token;
    }
    auto token = std::make_shared<CancelToken>();
    PrunePendingLocked();
    auto pending = FindPendingLocked(id);
    if (pending != pending_.end()) {
      pending_.erase(pending);
      if (early == Early::kHonour) token->Cancel();
    }
    active_.emplace(id, Entry{token, 1, group});
    return token;
  }

  struct Entry {
    TokenPtr token;
    int refs = 0;
    Group group = Group::kNone;
  };
  struct Pending {
    std::string id;
    std::chrono::steady_clock::time_point at;
  };

  std::deque<Pending>::iterator FindPendingLocked(const std::string& id) {
    return std::find_if(pending_.begin(), pending_.end(),
                        [&](const Pending& p) { return p.id == id; });
  }

  void PrunePendingLocked() {
    if (pending_.empty()) return;
    const auto now = clock_();
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                  [&](const Pending& p) { return now - p.at >= kEarlyTtl; }),
                   pending_.end());
  }

  Clock clock_;
  mutable std::mutex mu_;
  std::unordered_map<std::string, Entry> active_;
  std::deque<Pending> pending_;
};

inline TokenPtr Register(const std::string& id, Early early, Group group = Group::kNone) {
  return Registry::Instance().Register(id, early, group);
}
inline bool RegisterIfAbsent(const std::string& id, Early early, Group group = Group::kNone) {
  return Registry::Instance().RegisterIfAbsent(id, early, group);
}
inline TokenPtr Lookup(const std::string& id) { return Registry::Instance().Lookup(id); }
inline void Unregister(const std::string& id) { Registry::Instance().Unregister(id); }
inline bool Cancel(const std::string& id) { return Registry::Instance().Cancel(id); }
inline bool IsCancelled(const std::string& id) { return Registry::Instance().IsCancelled(id); }
inline void CancelGroup(Group group) { Registry::Instance().CancelGroup(group); }

/** Registers an id for the lifetime of the scope (the iOS bridges hold one in a shared_ptr). */
class ScopedCancel {
 public:
  ScopedCancel(const std::string& id, Early early, Group group = Group::kNone)
      : id_(id), token_(Register(id, early, group)) {}
  ~ScopedCancel() { Unregister(id_); }
  ScopedCancel(const ScopedCancel&) = delete;
  ScopedCancel& operator=(const ScopedCancel&) = delete;

  const std::shared_ptr<CancelToken>& token() const { return token_; }
  std::atomic<bool>* flag() const { return &token_->flag; }
  bool IsCancelled() const { return token_->IsCancelled(); }

 private:
  std::string id_;
  TokenPtr token_;
};

/**
 * A registration that Kotlin holds as a `Long`: the flag the native decode / encode / ingest loops
 * read, kept alive until `ReleaseLease`. The handle is the lease, `LeaseFlag` its flag.
 */
struct Lease {
  std::string id;
  TokenPtr token;
  std::atomic<bool> released{false};

  /** Ends the registration once; later calls do nothing. */
  void Release() {
    if (!released.exchange(true, std::memory_order_acq_rel)) Unregister(id);
  }
  /** A released lease no longer reports a cancel. */
  bool IsCancelled() const {
    return !released.load(std::memory_order_acquire) && token->IsCancelled();
  }
};

inline int64_t AcquireLease(const std::string& id, Early early, Group group = Group::kNone) {
  auto* lease = new Lease{id, Register(id, early, group)};
  return reinterpret_cast<int64_t>(lease);
}

/**
 * Ends the lease's registration and frees it. The handle is invalid afterwards, so the Kotlin
 * `Lease` hands it over exactly once (its `close` is idempotent).
 */
inline void ReleaseLease(int64_t handle) {
  if (handle == 0) return;
  auto* lease = reinterpret_cast<Lease*>(handle);
  lease->Release();
  delete lease;
}

inline std::atomic<bool>* LeaseFlag(int64_t handle) {
  return handle == 0 ? nullptr : &reinterpret_cast<Lease*>(handle)->token->flag;
}

}  // namespace cancel
}  // namespace sherpaonnx
