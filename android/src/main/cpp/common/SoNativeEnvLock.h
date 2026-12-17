#pragma once

#include <shared_mutex>

namespace sherpa_onnx {

// One environment per process. PrepareQnnRuntime is the sole writer. Native engine
// builds and probes share the lock because ORT and device libraries can call getenv.
// Running an existing engine doesn't initialize a device or change its search path.
//
// Order: feature loadMutex_ (after draining) -> environment -> QNN library mutex.
// Never take the environment lock under the engine registry mutex_, or enter the
// registry, wait for leases/releases, or call JS while holding it. Prepare never
// takes feature or probe locks. Take a read lock only once per call chain:
// shared_mutex is non-recursive, even for readers.
inline std::shared_mutex& NativeEnvMutex() {
  static std::shared_mutex mutex;
  return mutex;
}

}  // namespace sherpa_onnx
