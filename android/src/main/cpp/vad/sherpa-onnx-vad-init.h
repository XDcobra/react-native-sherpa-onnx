/**
 * sherpa-onnx-vad-init.h
 *
 * The one VAD init path of both platforms. ResolveVadInit turns the options the caller sent (an
 * OptionMap, see common/init/SoInitRequest.h) into the complete engine config before anything is
 * released: the envelope, the option rows (kVadInitRows), the model kind (the model kind table),
 * the custom path validation or the model detection of an auto init (the quantization included)
 * and the deferred window default. Every failure is a SoInitError; kVadCodes turns it into the
 * public code. The bridges only convert, call the registry (common/init/SoEngineRegistry.h) and
 * reject with the code row.
 */

#ifndef SHERPA_ONNX_VAD_INIT_H
#define SHERPA_ONNX_VAD_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-vad-engine-wrapper.h"
#include "sherpa-onnx-vad-init-defaults.h"

#include <cstdint>

namespace sherpaonnx {

/** The VAD codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kVadCodes{
    "VAD_INVALID_ARGUMENT", "VAD_INIT_FAILED",   "VAD_OUT_OF_MEMORY",
    "VAD_PROVIDER_FAILED",  "VAD_INSTANCE_BUSY", "VAD_INSTANCE_NOT_FOUND",
    "VAD_DESTROY_FAILED",
};

/** The window of an unset windowSize: the default of the model kind (silero 512, ten 256). */
inline int32_t VadDefaultWindowSize(const VadModelKind& kind) {
  return kind == VadModelKind::kTenVad ? VadInitDefaults::kWindowSizeTen : VadInitDefaults::kWindowSizeSilero;
}

using VadInitRows = SoInitRows<VadEngineConfig, VadModelKind>;

/**
 * The VAD options (public TS names = bridge keys): a new VAD option is one row here. Rules per
 * kind in common/init/SoInitOptionTable.h: sampleRate, numThreads and windowSize below 1 take
 * the default; a negative scoreThreshold or duration is an invalid option.
 */
inline constexpr VadInitRows::Row kVadInitRows[] = {
    VadInitRows::NumThreads(&VadEngineConfig::numThreads, VadInitDefaults::kNumThreads),
    VadInitRows::Provider(&VadEngineConfig::provider, VadInitDefaults::kProvider),
    VadInitRows::Debug(&VadEngineConfig::debug, VadInitDefaults::kDebug),
    VadInitRows::Count("sampleRate", &VadEngineConfig::sampleRate, 1, VadInitDefaults::kSampleRate),
    VadInitRows::NonNegativeFloat("scoreThreshold", &VadEngineConfig::scoreThreshold,
                                  VadInitDefaults::kScoreThreshold),
    VadInitRows::NonNegativeWhole("minSpeechDurationMs", &VadEngineConfig::minSpeechDurationMs,
                                  VadInitDefaults::kMinSpeechDurationMs),
    VadInitRows::NonNegativeWhole("minSilenceDurationMs", &VadEngineConfig::minSilenceDurationMs,
                                  VadInitDefaults::kMinSilenceDurationMs),
    VadInitRows::NonNegativeWhole("maxSpeechDurationMs", &VadEngineConfig::maxSpeechDurationMs,
                                  VadInitDefaults::kMaxSpeechDurationMs),
    VadInitRows::CountOf("windowSize", &VadEngineConfig::windowSize, 1, &VadDefaultWindowSize),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the VAD rows;
 * `modelPaths`: the path map of a custom init. The complete config, or the SoInitError of the
 * first failure (the option rows are checked before any model I/O).
 */
SoInitError ResolveVadInit(const OptionMap& options, const OptionMap& modelPaths, VadEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError VadLoadError(const VadEngineInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "VAD engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_VAD_INIT_H
