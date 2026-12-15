#pragma once

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__ANDROID__)
#include <android/log.h>
#elif defined(__APPLE__) && TARGET_OS_IPHONE
#include <os/log.h>
#else
#include <cstdio>
#endif
#include <exception>

namespace sherpaonnx {

inline void SoLogCleanupFailure(const char* operation, const char* detail) noexcept {
#if defined(__ANDROID__)
  __android_log_print(ANDROID_LOG_ERROR, "SherpaOnnx", "%s: %s", operation, detail);
#elif defined(__APPLE__) && TARGET_OS_IPHONE
  os_log_error(OS_LOG_DEFAULT, "[SherpaOnnx] %{public}s: %s", operation, detail);
#else
  std::fprintf(stderr, "[SherpaOnnx] %s: %s\n", operation, detail);
#endif
}

// Destructors, noexcept moves and background cleanup have no caller to reject.
// Explicit lifecycle calls must still report failures through their bridge.
template <class Release>
void SoReleaseNoThrow(Release&& release) noexcept {
  try {
    release();
  } catch (const std::exception& e) {
    SoLogCleanupFailure("release failed", e.what());
  } catch (...) {
    SoLogCleanupFailure("release failed", "unknown exception");
  }
}

}  // namespace sherpaonnx
