/**
 * KwsInitDefaults.h
 *
 * Defaults of the keyword-spotting pipeline that both bridges (Kotlin, ObjC++) read from here.
 */

#ifndef SHERPA_ONNX_KWS_INIT_DEFAULTS_H
#define SHERPA_ONNX_KWS_INIT_DEFAULTS_H

#include "StreamingChunkSize.h"

#include <cstdint>

namespace sherpaonnx {

/** Samples per drain: 100 ms at 16 kHz, for a low wake latency. */
constexpr int32_t kKwsChunkSizeDefault = 1600;

/** The chunk size a pipeline start uses; unset or <= 0 gives the default. */
inline int32_t ResolveKwsChunkSize(double requested) {
  return ResolveStreamingChunkSize(requested, kKwsChunkSizeDefault);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_KWS_INIT_DEFAULTS_H
