/**
 * sherpa-onnx-tts-init-defaults.h
 *
 * The single source of the TTS init defaults. The option rows (kTtsInitRows in
 * sherpa-onnx-tts-init.h), the engine config (TtsEngineConfig) and the per-call generation
 * options (sherpa-onnx-tts-generation-options.h) take their defaults from here; the bridges
 * (Kotlin, ObjC++) hold no literal. The TS docs (tts/types.ts, docs/tts-offline.md) state the same
 * values; a jest guard compares them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_TTS_INIT_DEFAULTS_H
#define SHERPA_ONNX_TTS_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct TtsInitDefaults {
  static constexpr int32_t kNumThreads = 2;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
  /** Sentences per generated batch (OfflineTtsConfig.max_num_sentences). */
  static constexpr int32_t kMaxNumSentences = 1;
  /** Silence between sentences, init level and the default of a generation call. */
  static constexpr float kSilenceScale = 0.2f;
  /** The accepted silenceScale range (init and generation); outside is an invalid argument. */
  static constexpr float kSilenceScaleMin = 0.01f;
  static constexpr float kSilenceScaleMax = 10.0f;
  static constexpr float kNoiseScale = 0.667f;
  static constexpr float kNoiseScaleW = 0.8f;
  static constexpr float kLengthScale = 1.0f;
  /** A generation call without sid / speed / numSteps. */
  static constexpr int32_t kSid = 0;
  static constexpr float kSpeed = 1.0f;
  static constexpr int32_t kNumSteps = 5;
  /** Zipvoice runs with one thread (peak RAM). */
  static constexpr int32_t kZipvoiceNumThreads = 1;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_TTS_INIT_DEFAULTS_H
