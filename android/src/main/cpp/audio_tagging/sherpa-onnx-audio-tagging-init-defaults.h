/**
 * sherpa-onnx-audio-tagging-init-defaults.h
 *
 * The single source of the audio tagging init defaults (the offline engine and its live overload
 * share them). The option rows (kAudioTaggingInitRows in sherpa-onnx-audio-tagging-init.h) and the
 * engine config take their defaults from here; the bridges (Kotlin, ObjC++) hold no literal. The TS
 * docs (audio-tagging/types.ts, docs/audio-tagging-offline.md) state the same values; a jest guard
 * compares them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_AUDIO_TAGGING_INIT_DEFAULTS_H
#define SHERPA_ONNX_AUDIO_TAGGING_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct AudioTaggingInitDefaults {
  /** Events per tag call when the call sets no topK of its own. */
  static constexpr int32_t kTopK = 5;
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_AUDIO_TAGGING_INIT_DEFAULTS_H
