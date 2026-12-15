/**
 * sherpa-onnx-language-id-init-defaults.h
 *
 * The single source of the language identification init defaults (the offline engine and its live
 * overload share them). The option rows (kLanguageIdInitRows in sherpa-onnx-language-id-init.h) and
 * the engine config take their defaults from here; the bridges (Kotlin, ObjC++) hold no literal.
 * The TS docs (language-identification/types.ts, docs/language-identification-offline.md) state the
 * same values; a jest guard compares them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_LANGUAGE_ID_INIT_DEFAULTS_H
#define SHERPA_ONNX_LANGUAGE_ID_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct LanguageIdInitDefaults {
  /** Whisper tail padding frames; -1 = the engine's own default. */
  static constexpr int32_t kTailPaddings = -1;
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_LANGUAGE_ID_INIT_DEFAULTS_H
