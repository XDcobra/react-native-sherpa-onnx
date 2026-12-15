/**
 * sherpa-onnx-kws-init-defaults.h
 *
 * The single source of the keyword-spotting defaults: the init scalars and the pipeline chunk
 * size. The option rows (kKwsInitRows in sherpa-onnx-kws-init.h) take their defaults from here;
 * the bridges (Kotlin, ObjC++) hold no literal. The TS docs (kws/types.ts, docs/kws-streaming.md)
 * state the same values; a jest guard compares them with this file. Header-only.
 *
 * keywordsScore and keywordsThreshold are passed through as given (a negative score is valid).
 */

#ifndef SHERPA_ONNX_KWS_INIT_DEFAULTS_H
#define SHERPA_ONNX_KWS_INIT_DEFAULTS_H

#include "StreamingChunkSize.h"

#include <cstdint>

namespace sherpaonnx {

struct KwsInitDefaults {
  static constexpr float kKeywordsScore = 1.5f;
  static constexpr float kKeywordsThreshold = 0.25f;
  static constexpr int32_t kNumTrailingBlanks = 2;
  static constexpr int32_t kMaxActivePaths = 4;
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

/** Samples per drain: 100 ms at 16 kHz, for a low wake latency. */
constexpr int32_t kKwsChunkSizeDefault = 1600;

/** The chunk size a pipeline start uses (see StreamingChunkSize.h); false when rejected. */
inline bool ResolveKwsChunkSize(double requested, int32_t sampleRate, int32_t* out) {
  return ResolveStreamingChunkSize(requested, kKwsChunkSizeDefault, sampleRate, out);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_KWS_INIT_DEFAULTS_H
