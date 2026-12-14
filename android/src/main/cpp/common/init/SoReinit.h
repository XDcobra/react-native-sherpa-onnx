/**
 * SoReinit.h
 *
 * The one re-init policy of the engine registries, for both platforms: release first, then load.
 * A second copy of a large model next to the old one would double the peak memory (a low-RAM
 * phone cannot hold two), so re-initialising an instance releases its engine before the new one
 * loads. When the load of a re-init fails the id stays registered but uninitialized: every use
 * then answers like an id that was never initialized (the module's not-initialized code), and a
 * later init of the same id works. A first init that fails leaves nothing behind. The caller stops the live pipeline of the instance first.
 *
 * SoEngineRegistry maps an instance id to an engine; a null engine is "registered but
 * uninitialized". The lock is held for map access only, never during the (long) release or load.
 * Calls for one id are serialised by the bridge (the module lifecycle queue / executor). Header-only.
 *
 * Engine requirements: default constructible and `void release()`.
 */

#ifndef SHERPA_ONNX_SO_REINIT_H
#define SHERPA_ONNX_SO_REINIT_H

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace sherpaonnx {

enum class SoReinitResult {
  kReady,      // the new engine is registered
  kFailed,     // the load failed: the id is registered, uninitialized
  kDestroyed,  // the id was destroyed while the engine loaded: the new engine was released
};

template <class Engine>
class SoEngineRegistry {
 public:
  using Ptr = std::shared_ptr<Engine>;

  /** The engine of `id`; nullptr when unknown or uninitialized. */
  Ptr get(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = map_.find(id);
    return it == map_.end() ? nullptr : it->second;
  }

  /** True for an initialized or uninitialized (failed re-init) id. */
  bool registered(const std::string& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return map_.find(id) != map_.end();
  }

  /** Destroy: drops the id (initialized or not) and returns its engine (may be null) to release. */
  Ptr remove(const std::string& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = map_.find(id);
    if (it == map_.end()) return nullptr;
    Ptr engine = std::move(it->second);
    map_.erase(it);
    return engine;
  }

  /** Shutdown: drops every id and returns the engines. */
  std::unordered_map<std::string, Ptr> removeAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::unordered_map<std::string, Ptr> all;
    all.swap(map_);
    return all;
  }

  /**
   * Release first, then load. `init(Engine&)` returns true when the engine loaded. The id is
   * registered (uninitialized) from the first step, so a failed init leaves it that way. When
   * `*loaded` is non-null it receives the new engine on kReady.
   */
  template <class Init>
  SoReinitResult reinit(const std::string& id, Init&& init, Ptr* loaded = nullptr) {
    Ptr old;
    bool existed = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      existed = map_.find(id) != map_.end();
      Ptr& slot = map_[id];
      old = std::move(slot);
      slot = nullptr;
    }
    if (old) {
      old->release();
      old.reset();
    }
    Ptr candidate = std::make_shared<Engine>();
    if (!init(*candidate)) {
      candidate->release();
      if (!existed) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = map_.find(id);
        if (it != map_.end() && it->second == nullptr) map_.erase(it);
      }
      return SoReinitResult::kFailed;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = map_.find(id);
      if (it != map_.end()) {
        it->second = candidate;
        if (loaded) *loaded = candidate;
        return SoReinitResult::kReady;
      }
    }
    candidate->release();
    return SoReinitResult::kDestroyed;
  }

 private:
  mutable std::mutex mutex_;
  std::unordered_map<std::string, Ptr> map_;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_REINIT_H
