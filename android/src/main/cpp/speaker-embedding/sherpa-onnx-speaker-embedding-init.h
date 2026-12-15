/**
 * sherpa-onnx-speaker-embedding-init.h
 *
 * The one speaker embedding init path of both platforms. ResolveSpeakerEmbeddingInit turns the
 * options the caller sent (an OptionMap, see common/init/SoInitRequest.h) into the complete
 * extractor config before anything is released: the envelope, the option rows
 * (kSpeakerEmbeddingInitRows), the model kind (the model kind table), the custom path validation or
 * the model detection of an auto init (the quantization included). ResolveSpeakerEmbeddingManagerInit
 * does the same for the manager (its dimension). Every failure is a SoInitError; the code rows
 * kSpeakerEmbeddingCodes (extractor) and kSpeakerEmbeddingManagerCodes (manager) turn it into the
 * public code. The bridges only convert, call the shared registries
 * (speaker-embedding-registry.h) and reject with the code row.
 */

#ifndef SHERPA_ONNX_SPEAKER_EMBEDDING_INIT_H
#define SHERPA_ONNX_SPEAKER_EMBEDDING_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-speaker-embedding-init-defaults.h"
#include "sherpa-onnx-speaker-embedding-wrapper.h"

#include <cstdint>
#include <string>

namespace sherpaonnx {

/** The speaker embedding codes of each SoInitErrorKind (common/init/SoInitError.h), extractor. */
inline constexpr SoModuleCodes kSpeakerEmbeddingCodes{
    "SPEAKER_EMBEDDING_INVALID_ARGUMENT", "SPEAKER_EMBEDDING_INIT_FAILED",   "SPEAKER_EMBEDDING_OUT_OF_MEMORY",
    "SPEAKER_EMBEDDING_PROVIDER_FAILED",  "SPEAKER_EMBEDDING_INSTANCE_BUSY", "SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND",
    "SPEAKER_EMBEDDING_DESTROY_FAILED",
};

/** The same kinds for a manager: its create failure is SPEAKER_EMBEDDING_MANAGER_FAILED. */
inline constexpr SoModuleCodes kSpeakerEmbeddingManagerCodes{
    "SPEAKER_EMBEDDING_INVALID_ARGUMENT", "SPEAKER_EMBEDDING_MANAGER_FAILED", "SPEAKER_EMBEDDING_OUT_OF_MEMORY",
    "SPEAKER_EMBEDDING_MANAGER_FAILED",   "SPEAKER_EMBEDDING_INSTANCE_BUSY",   "SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND",
    "SPEAKER_EMBEDDING_DESTROY_FAILED",
};

using SpeakerEmbeddingInitRows = SoInitRows<SpeakerEmbeddingEngineConfig, SpeakerEmbeddingModelKind>;

/**
 * The speaker embedding options (public TS names = bridge keys): a new option is one row here.
 * Rules per kind in common/init/SoInitOptionTable.h: numThreads below 1 takes the default; blank
 * text takes the default.
 */
inline constexpr SpeakerEmbeddingInitRows::Row kSpeakerEmbeddingInitRows[] = {
    SpeakerEmbeddingInitRows::NumThreads(&SpeakerEmbeddingEngineConfig::numThreads,
                                         SpeakerEmbeddingInitDefaults::kNumThreads),
    SpeakerEmbeddingInitRows::Provider(&SpeakerEmbeddingEngineConfig::provider,
                                       SpeakerEmbeddingInitDefaults::kProvider),
    SpeakerEmbeddingInitRows::Debug(&SpeakerEmbeddingEngineConfig::debug, SpeakerEmbeddingInitDefaults::kDebug),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the rows; `modelPaths`:
 * the path map of a custom init. The complete config, or the SoInitError of the first failure (the
 * option rows are checked before any model I/O).
 */
SoInitError ResolveSpeakerEmbeddingInit(const OptionMap& options, const OptionMap& modelPaths,
                                        SpeakerEmbeddingEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError SpeakerEmbeddingLoadError(const SpeakerEmbeddingInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "Speaker embedding engine load failed" : result.error);
}

/** The resolved config of a manager: the dimension of the embeddings it holds. */
struct SpeakerEmbeddingManagerConfig {
  int32_t dim = 0;
};

/** What a manager create reports (the shape the registry load and the bridges share). */
struct SpeakerEmbeddingManagerLoadResult {
  bool success = false;
  bool outOfMemory = false;
  std::string error;
  /** A manager runs no execution provider; the fields keep the shape of an engine init result. */
  std::string executionProvider = "cpu";
  std::string providerReport;
};

/**
 * `options` carries `dim` (a whole number of at least 1); anything else is a kInvalidOption naming
 * the key. `modelPaths` is unused (a manager has no model); it keeps the shape of ResolveXxxInit.
 */
SoInitError ResolveSpeakerEmbeddingManagerInit(const OptionMap& options, const OptionMap& modelPaths,
                                               SpeakerEmbeddingManagerConfig* out);

/** Creates the manager of `config`; the result carries the failure kind flags. */
inline SpeakerEmbeddingManagerLoadResult LoadSpeakerEmbeddingManager(SpeakerEmbeddingManagerWrapper& manager,
                                                                     const SpeakerEmbeddingManagerConfig& config) {
  SpeakerEmbeddingManagerLoadResult result;
  bool outOfMemory = false;
  result.success = manager.create(config.dim, &outOfMemory);
  result.outOfMemory = outOfMemory;
  if (!result.success) result.error = "Failed to create the speaker embedding manager";
  return result;
}

/** The SoInitError of a failed manager create (out of memory, else load). */
inline SoInitError SpeakerEmbeddingManagerLoadError(const SpeakerEmbeddingManagerLoadResult& result) {
  return SoLoadError(result.outOfMemory, false,
                     result.error.empty() ? "Speaker embedding manager create failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SPEAKER_EMBEDDING_INIT_H
