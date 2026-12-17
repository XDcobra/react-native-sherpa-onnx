#pragma once

#include <mutex>
#include <shared_mutex>
#include <type_traits>

#ifndef NDEBUG
#include <cstdio>
#include <cstdlib>
#endif

namespace sherpa_onnx {

// One environment per process. PrepareQnnRuntime is the sole writer. Native engine
// builds and probes share the lock because ORT and device libraries can call getenv.
// Running an existing engine doesn't initialize a device or change its search path.
//
// Order: feature loadMutex_ (after draining) -> environment -> QNN library mutex.
// Never take the environment lock under the engine registry mutex_, or enter the
// registry, wait for leases/releases, or call JS while holding it. Prepare never
// takes feature or probe locks.
namespace native_env_detail {

inline std::shared_mutex& Mutex() {
  static std::shared_mutex mutex;
  return mutex;
}

#ifndef NDEBUG
// Non-recursive ownership means each thread has depth zero or one, with a mode.
enum class Ownership { kNone, kReader, kWriter };
inline thread_local Ownership ownership = Ownership::kNone;

[[noreturn]] inline void Fail(const char* message) {
  std::fputs(message, stderr);
  std::abort();
}
#endif

template <bool Read>
class Lock {
 public:
  Lock() : lock_(MutexForAcquisition()) {
#ifndef NDEBUG
    MarkAcquired();
#endif
  }

  explicit Lock(std::try_to_lock_t) : lock_(MutexForAcquisition(), std::try_to_lock) {
#ifndef NDEBUG
    if (owns_lock()) MarkAcquired();
#endif
  }

  ~Lock() {
#ifndef NDEBUG
    if (owns_lock()) ownership = Ownership::kNone;
#endif
  }

  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;

  bool owns_lock() const noexcept { return lock_.owns_lock(); }

 private:
  static std::shared_mutex& MutexForAcquisition() {
#ifndef NDEBUG
    if (ownership != Ownership::kNone) Fail("Native environment lock: nested acquisition\n");
#endif
    return Mutex();
  }

#ifndef NDEBUG
  static void MarkAcquired() {
    ownership = Read ? Ownership::kReader : Ownership::kWriter;
  }
#endif

  std::conditional_t<Read, std::shared_lock<std::shared_mutex>,
                     std::unique_lock<std::shared_mutex>> lock_;
};

}  // namespace native_env_detail

// Acquire once per call chain. The mutex is non-recursive in both modes.
// Callees such as PinQnnEngineLibraries reuse the caller's NativeEnvReadLock
// and verify that contract with AssertNativeEnvReadLocked.
using NativeEnvReadLock = native_env_detail::Lock<true>;
using NativeEnvWriteLock = native_env_detail::Lock<false>;

inline void AssertNativeEnvReadLocked() noexcept {
#ifndef NDEBUG
  if (native_env_detail::ownership != native_env_detail::Ownership::kReader) {
    native_env_detail::Fail("Native environment lock: caller must hold a read lock\n");
  }
#endif
}

}  // namespace sherpa_onnx
