/**
 * sherpa-onnx-vad-init-defaults.h
 *
 * The single source of the VAD init defaults. The option rows (kVadInitRows in
 * sherpa-onnx-vad-init.h) and the engine config (VadEngineConfig) take their defaults from here;
 * the bridges (Kotlin, ObjC++) hold no literal. The TS docs (vad/types.ts, docs/vad-streaming.md)
 * state the same values; a jest guard compares them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_VAD_INIT_DEFAULTS_H
#define SHERPA_ONNX_VAD_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct VadInitDefaults {
  static constexpr int32_t kSampleRate = 16000;
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
  static constexpr float kScoreThreshold = 0.5f;
  static constexpr int32_t kMinSpeechDurationMs = 250;
  static constexpr int32_t kMinSilenceDurationMs = 250;
  static constexpr int32_t kMaxSpeechDurationMs = 5000;
  static constexpr int32_t kWindowSizeSilero = 512;
  static constexpr int32_t kWindowSizeTen = 256;
  /** Seconds of audio the detector buffers (not a public option). */
  static constexpr float kBufferSizeSeconds = 30.f;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_VAD_INIT_DEFAULTS_H
