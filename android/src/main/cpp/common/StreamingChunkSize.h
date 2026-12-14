/**
 * StreamingChunkSize.h
 *
 * Samples one pipeline worker drains per step. A request that is unset (<= 0 on the Android
 * bridge, nil on iOS), not finite, not positive, or above the int32 range gets the feature
 * default. The feature headers pass their own default; this is the one rule. Header-only.
 */

#ifndef SHERPA_ONNX_STREAMING_CHUNK_SIZE_H
#define SHERPA_ONNX_STREAMING_CHUNK_SIZE_H

#include <cmath>
#include <cstdint>
#include <limits>

namespace sherpaonnx {

inline int32_t ResolveStreamingChunkSize(double requested, int32_t featureDefault) {
  if (!std::isfinite(requested) || requested < 1.0 ||
      requested > static_cast<double>(std::numeric_limits<int32_t>::max())) {
    return featureDefault;
  }
  return static_cast<int32_t>(requested);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_STREAMING_CHUNK_SIZE_H
