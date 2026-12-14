/**
 * sherpa-onnx-stt-init-defaults.h
 *
 * The single source of the offline STT init defaults. The option rows (kSttInitRows in
 * sherpa-onnx-stt-init.h) and the engine config (SttEngineConfig) take their defaults from here;
 * the bridges (Kotlin, ObjC++) hold no literal. The TS docs (stt/types.ts, docs/stt-offline.md)
 * state the same values; a jest guard compares them with this file. Header-only.
 *
 * dither is accepted and kept, but the bundled sherpa-onnx CXX API has no dither setting, so it
 * has no runtime effect (the streaming STT does the same).
 */

#ifndef SHERPA_ONNX_STT_INIT_DEFAULTS_H
#define SHERPA_ONNX_STT_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct SttInitDefaults {
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
  static constexpr float kHotwordsScore = 1.5f;
  static constexpr float kDither = 0.0f;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_STT_INIT_DEFAULTS_H
