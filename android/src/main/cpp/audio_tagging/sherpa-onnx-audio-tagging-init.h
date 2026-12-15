/**
 * sherpa-onnx-audio-tagging-init.h
 *
 * The one audio tagging init path of both platforms (the offline engine; its live overload runs on
 * the same engine). ResolveAudioTaggingInit turns the options the caller sent (an OptionMap, see
 * common/init/SoInitRequest.h) into the complete engine config before anything is released: the
 * envelope, the option rows (kAudioTaggingInitRows), the model kind (the model kind table; an auto
 * init without a kind cue fails, there is no silent kind), the custom path validation or the model
 * detection of an auto init (the quantization included). Every failure is a SoInitError;
 * kAudioTaggingCodes turns it into the public code. The bridges only convert, call the registry
 * (common/init/SoEngineRegistry.h) and reject with the code row.
 */

#ifndef SHERPA_ONNX_AUDIO_TAGGING_INIT_H
#define SHERPA_ONNX_AUDIO_TAGGING_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-audio-tagging-init-defaults.h"
#include "sherpa-onnx-audio-tagging-wrapper.h"
#include "sherpa-onnx-model-detect.h"

namespace sherpaonnx {

/** The audio tagging codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kAudioTaggingCodes{
    "AUDIO_TAGGING_INVALID_ARGUMENT", "AUDIO_TAGGING_INIT_FAILED",   "AUDIO_TAGGING_OUT_OF_MEMORY",
    "AUDIO_TAGGING_PROVIDER_FAILED",  "AUDIO_TAGGING_INSTANCE_BUSY", "AUDIO_TAGGING_INSTANCE_NOT_FOUND",
    "AUDIO_TAGGING_DESTROY_FAILED",
};

using AudioTaggingInitRows = SoInitRows<AudioTaggingEngineConfig, AudioTaggingModelKind>;

/**
 * The audio tagging options (public TS names = bridge keys): a new option is one row here. Rules
 * per kind in common/init/SoInitOptionTable.h: topK and numThreads below 1 take the default; blank
 * text takes the default.
 */
inline constexpr AudioTaggingInitRows::Row kAudioTaggingInitRows[] = {
    AudioTaggingInitRows::Count("topK", &AudioTaggingEngineConfig::topK, 1, AudioTaggingInitDefaults::kTopK),
    AudioTaggingInitRows::NumThreads(&AudioTaggingEngineConfig::numThreads, AudioTaggingInitDefaults::kNumThreads),
    AudioTaggingInitRows::Provider(&AudioTaggingEngineConfig::provider, AudioTaggingInitDefaults::kProvider),
    AudioTaggingInitRows::Debug(&AudioTaggingEngineConfig::debug, AudioTaggingInitDefaults::kDebug),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the audio tagging
 * rows; `modelPaths`: the path map of a custom init. The complete config, or the SoInitError of the
 * first failure (the option rows are checked before any model I/O).
 */
SoInitError ResolveAudioTaggingInit(const OptionMap& options, const OptionMap& modelPaths,
                                    AudioTaggingEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError AudioTaggingLoadError(const AudioTaggingInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "Audio tagging engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_AUDIO_TAGGING_INIT_H
