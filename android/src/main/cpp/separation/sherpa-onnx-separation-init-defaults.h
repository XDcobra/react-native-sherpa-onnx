/**
 * sherpa-onnx-separation-init-defaults.h
 *
 * The single source of the separation init defaults (the offline engine and its live overload share
 * them). The option rows (kSeparationInitRows in sherpa-onnx-separation-init.h) and the engine
 * config take their defaults from here; the bridges (Kotlin, ObjC++) hold no literal. The TS docs
 * (separation/types.ts, docs/separation-offline.md) state the same values; a jest guard compares
 * them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_SEPARATION_INIT_DEFAULTS_H
#define SHERPA_ONNX_SEPARATION_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct SeparationInitDefaults {
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SEPARATION_INIT_DEFAULTS_H
