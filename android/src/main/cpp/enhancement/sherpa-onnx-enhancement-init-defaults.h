/**
 * sherpa-onnx-enhancement-init-defaults.h
 *
 * The single source of the enhancement init defaults (offline and streaming share them). The
 * option rows (kEnhancementInitRows in sherpa-onnx-enhancement-init.h) and the engine config take
 * their defaults from here; the bridges (Kotlin, ObjC++) hold no literal. The TS docs
 * (enhancement/types.ts, docs/enhancement-offline.md, docs/enhancement-streaming.md) state the
 * same values; a jest guard compares them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_ENHANCEMENT_INIT_DEFAULTS_H
#define SHERPA_ONNX_ENHANCEMENT_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct EnhancementInitDefaults {
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ENHANCEMENT_INIT_DEFAULTS_H
