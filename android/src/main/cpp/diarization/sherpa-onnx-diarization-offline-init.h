/**
 * sherpa-onnx-diarization-offline-init.h
 *
 * The one offline diarization init path of both platforms. ResolveDiarizationInit turns the
 * options the caller sent (an OptionMap) into the complete engine config before anything is
 * released: the option rows (kDiarizationInitRows) and the two required model paths
 * (segmentationModel, embeddingModel; the TS layer resolves a model source to its file, the
 * quantization of an auto source is applied by that detection). Every failure is a SoInitError;
 * kDiarizationCodes turns it into the public code. The bridges only convert, call the registry
 * (common/init/SoEngineRegistry.h) and reject with the code row.
 *
 * The embedding model of a diarization engine comes from the process-wide embedding model cache
 * (speaker-embedding/speaker-embedding-runner.h), not from the speaker embedding instance
 * registries: a diarization engine takes no extractor id.
 */

#ifndef SHERPA_ONNX_DIARIZATION_OFFLINE_INIT_H
#define SHERPA_ONNX_DIARIZATION_OFFLINE_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-diarization-init-defaults.h"
#include "sherpa-onnx-diarization-wrapper.h"

namespace sherpaonnx {

/** The diarization codes of each SoInitErrorKind (common/init/SoInitError.h); both engines share them. */
inline constexpr SoModuleCodes kDiarizationCodes{
    "DIARIZATION_INVALID_ARGUMENT", "DIARIZATION_INIT_FAILED",   "DIARIZATION_OUT_OF_MEMORY",
    "DIARIZATION_PROVIDER_FAILED",  "DIARIZATION_INSTANCE_BUSY", "DIARIZATION_INSTANCE_NOT_FOUND",
    "DIARIZATION_DESTROY_FAILED",
};

struct DiarizationNoContext {};
using DiarizationInitRows = SoInitRows<DiarizationEngineConfig, DiarizationNoContext>;

/**
 * The offline diarization options (public TS names = bridge keys): a new option is one row here.
 * Rules per kind in common/init/SoInitOptionTable.h: numClusters and numThreads below 1 take the
 * default; the durations cross in ms and are stored in seconds (a negative duration is an invalid
 * option); threshold is a finite number >= 0 (negative is an invalid option); windowShiftRatio is in [0, 1] (0 takes
 * the default) and minActiveRatio in [0, 1] (outside is an invalid option, never clamped).
 */
inline constexpr DiarizationInitRows::Row kDiarizationInitRows[] = {
    DiarizationInitRows::Text("segmentationModel", &DiarizationEngineConfig::segmentationModel, ""),
    DiarizationInitRows::Text("embeddingModel", &DiarizationEngineConfig::embeddingModel, ""),
    DiarizationInitRows::RangedFloat("windowShiftRatio", &DiarizationEngineConfig::windowShiftRatio,
                                     DiarizationInitDefaults::kWindowShiftRatio, 0.0f, 1.0f),
    DiarizationInitRows::Count("numClusters", &DiarizationEngineConfig::numClusters, 1,
                               DiarizationInitDefaults::kNumClusters),
    DiarizationInitRows::NonNegativeFloat("threshold", &DiarizationEngineConfig::threshold,
                                          DiarizationInitDefaults::kThreshold),
    DiarizationInitRows::Bool("computeConfidence", &DiarizationEngineConfig::computeConfidence,
                              DiarizationInitDefaults::kComputeConfidence),
    DiarizationInitRows::NonNegativeSecondsFromMs("minDurationOnMs", &DiarizationEngineConfig::minDurationOn,
                                       DiarizationInitDefaults::kMinDurationOnMs / 1000.0f),
    DiarizationInitRows::NonNegativeSecondsFromMs("minDurationOffMs", &DiarizationEngineConfig::minDurationOff,
                                       DiarizationInitDefaults::kMinDurationOffMs / 1000.0f),
    DiarizationInitRows::RangedFloat("minActiveRatio", &DiarizationEngineConfig::minActiveRatio,
                                     DiarizationInitDefaults::kMinActiveRatio, 0.0f, 1.0f),
    DiarizationInitRows::NumThreads(&DiarizationEngineConfig::numThreads, DiarizationInitDefaults::kNumThreads),
    DiarizationInitRows::Provider(&DiarizationEngineConfig::provider, DiarizationInitDefaults::kProvider),
    DiarizationInitRows::Debug(&DiarizationEngineConfig::debug, DiarizationInitDefaults::kDebug),
};

/**
 * `options`: the diarization rows and the two model paths. The complete config, or the SoInitError
 * of the first failure (the rows are checked before anything else; a missing model path is an
 * invalid option naming the keys).
 */
SoInitError ResolveDiarizationInit(const OptionMap& options, DiarizationEngineConfig* out);

/** The SoInitError of a failed engine load (invalid value, out of memory, provider, else load). */
inline SoInitError DiarizationLoadError(const DiarizationInitializeResult& result) {
  const std::string message = result.error.empty() ? "Diarization engine load failed" : result.error;
  if (result.invalidArgument) return SoInitError::Invalid("", message);
  return SoLoadError(result.outOfMemory, result.providerFailed, message);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_DIARIZATION_OFFLINE_INIT_H
