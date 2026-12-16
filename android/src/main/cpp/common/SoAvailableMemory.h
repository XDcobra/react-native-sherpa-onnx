#pragma once

#include <cstdint>
#include <cstdio>
#include <limits>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IOS && !TARGET_OS_SIMULATOR
#include <os/proc.h>
#endif
#endif

namespace sherpaonnx {

/** A current memory budget in bytes, or -1 on platforms without a supported query. */
inline int64_t SoAvailableMemory() {
#if defined(__ANDROID__) || defined(__linux__)
  std::FILE* file = std::fopen("/proc/meminfo", "r");
  if (file == nullptr) return -1;
  char line[256];
  int64_t result = -1;
  while (std::fgets(line, sizeof(line), file) != nullptr) {
    long long kb = 0;
    if (std::sscanf(line, "MemAvailable: %lld kB", &kb) == 1) {
      if (kb >= 0 && kb <= std::numeric_limits<int64_t>::max() / 1024) {
        result = static_cast<int64_t>(kb) * 1024;
      }
      break;
    }
  }
  std::fclose(file);
  return result;
#elif defined(__APPLE__) && TARGET_OS_IOS && !TARGET_OS_SIMULATOR
  if (__builtin_available(iOS 13.0, *)) {
    const auto bytes = os_proc_available_memory();
    // Zero is ambiguous (no app limit or already over limit). Treat it as
    // unknown so the Zipvoice preflight does not reject unlimited processes.
    if (bytes == 0) return -1;
    const auto max = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
    return bytes > max ? std::numeric_limits<int64_t>::max() : static_cast<int64_t>(bytes);
  }
  return -1;
#else
  return -1;
#endif
}

}  // namespace sherpaonnx
