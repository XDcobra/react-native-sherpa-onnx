#pragma once

#include <cstdint>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/**
 * What the SDK did about one memory-pressure signal. `frameCacheBytes*` count
 * the decoded frames of every video buffer (pinned frames stay);
 * `decodeSessionsDropped` is the number of buffers whose sticky decode session
 * was released; `idleDecodersClosed` is set when the idle decoders of the
 * decoder pool were closed. Both of the latter happen on Critical only.
 */
struct MemoryPressureReport {
  int64_t frameCacheBytesBefore = 0;
  int64_t frameCacheBytesAfter = 0;
  int videoBuffers = 0;
  int decodeSessionsDropped = 0;
  bool idleDecodersClosed = false;
  /** The video memory budget after the drop (all video buffers together). */
  int64_t budgetUsedBytes = 0;
  int64_t budgetLimitBytes = 0;

  int64_t frameCacheBytesFreed() const {
    return frameCacheBytesBefore > frameCacheBytesAfter
               ? frameCacheBytesBefore - frameCacheBytesAfter
               : 0;
  }
};

inline const char* MemoryPressureLevelName(MemoryPressureLevel level) {
  return level == MemoryPressureLevel::Critical ? "critical" : "moderate";
}

}  // namespace video
}  // namespace sherpa_onnx
