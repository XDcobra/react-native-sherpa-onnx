/**
 * sherpa-onnx-speaker-embedding-init-defaults.h
 *
 * The single source of the speaker embedding extractor init defaults. The option rows
 * (kSpeakerEmbeddingInitRows in sherpa-onnx-speaker-embedding-init.h) and the engine config take
 * their defaults from here; the bridges (Kotlin, ObjC++) hold no literal. The TS docs
 * (speaker-embedding/types.ts, docs/speaker-identification-offline.md) state the same values; a
 * jest guard compares them with this file. Header-only.
 */

#ifndef SHERPA_ONNX_SPEAKER_EMBEDDING_INIT_DEFAULTS_H
#define SHERPA_ONNX_SPEAKER_EMBEDDING_INIT_DEFAULTS_H

#include <cstdint>

namespace sherpaonnx {

struct SpeakerEmbeddingInitDefaults {
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SPEAKER_EMBEDDING_INIT_DEFAULTS_H
