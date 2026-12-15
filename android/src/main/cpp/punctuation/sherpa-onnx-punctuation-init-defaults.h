/**
 * sherpa-onnx-punctuation-init-defaults.h
 *
 * The single source of the punctuation init defaults (offline CT-Transformer and streaming
 * CNN-BiLSTM share them). The option rows (kPunctuationInitRows in sherpa-onnx-punctuation-init.h)
 * and the engine configs take their defaults from here; the bridges (Kotlin, ObjC++) hold no
 * literal. The TS docs (punctuation/types.ts, docs/punctuation-offline.md) state the same values;
 * a jest guard compares them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_PUNCTUATION_INIT_DEFAULTS_H
#define SHERPA_ONNX_PUNCTUATION_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct PunctuationInitDefaults {
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_PUNCTUATION_INIT_DEFAULTS_H
