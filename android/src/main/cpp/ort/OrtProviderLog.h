/**
 * Log line for execution-provider decisions (tag `SherpaOnnx:ort`): logcat on
 * Android, the unified log (os_log) on Apple platforms, stderr elsewhere.
 * stderr is not part of the iOS device log, so fprintf would hide these lines.
 */
#pragma once

#include <cstdarg>
#include <cstdio>

#if defined(__ANDROID__)
#include <android/log.h>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#include <os/log.h>
#endif

namespace sherpa_onnx {

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
inline void OrtProviderLog(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
#if defined(__ANDROID__)
  __android_log_vprint(ANDROID_LOG_INFO, "SherpaOnnx:ort", fmt, ap);
#elif defined(__APPLE__)
  char buf[2048];
  std::vsnprintf(buf, sizeof(buf), fmt, ap);
  os_log_with_type(OS_LOG_DEFAULT, OS_LOG_TYPE_DEFAULT, "[SherpaOnnx:ort] %{public}s", buf);
#if !TARGET_OS_IPHONE
  std::fprintf(stderr, "[SherpaOnnx:ort] %s\n", buf);
#endif
#else
  std::fprintf(stderr, "[SherpaOnnx:ort] ");
  std::vfprintf(stderr, fmt, ap);
  std::fprintf(stderr, "\n");
#endif
  va_end(ap);
}

}  // namespace sherpa_onnx
