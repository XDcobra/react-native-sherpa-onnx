/**
 * sherpa-onnx-diarization-streaming-init.h
 *
 * The one streaming diarization init path of both platforms. ResolveStreamingDiarizationInit turns
 * the options the caller sent (an OptionMap) into the complete engine config before anything is
 * released: the option rows (kStreamingDiarizationInitRows) and the required model path (`model`;
 * the TS layer resolves a model source or a custom config to the file, the quantization of an auto
 * source is applied by that detection). Every failure is a SoInitError; kDiarizationCodes (shared
 * with the offline engine) turns it into the public code.
 */

#ifndef SHERPA_ONNX_DIARIZATION_STREAMING_INIT_H
#define SHERPA_ONNX_DIARIZATION_STREAMING_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-diarization-init-defaults.h"
#include "sherpa-onnx-diarization-offline-init.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"

namespace sherpaonnx {

using StreamingDiarizationInitRows = SoInitRows<StreamingDiarizationEngineConfig, DiarizationNoContext>;

/**
 * The streaming diarization options (public TS names = bridge keys): a new option is one row here.
 * onset / offset are in [0, 1]; padding crosses in microseconds, the minimum durations in ms (stored
 * in seconds); medianWindow below 1 takes the default; chunkLen / rightContext / fifoLen below
 * their minimum take the model's own value (-1).
 */
inline constexpr StreamingDiarizationInitRows::Row kStreamingDiarizationInitRows[] = {
    StreamingDiarizationInitRows::Text("model", &StreamingDiarizationEngineConfig::modelPath, ""),
    StreamingDiarizationInitRows::Text("metadata", &StreamingDiarizationEngineConfig::metadataPath, ""),
    StreamingDiarizationInitRows::NumThreads(&StreamingDiarizationEngineConfig::numThreads,
                                             StreamingDiarizationInitDefaults::kNumThreads),
    StreamingDiarizationInitRows::Provider(&StreamingDiarizationEngineConfig::provider,
                                           StreamingDiarizationInitDefaults::kProvider),
    StreamingDiarizationInitRows::Debug(&StreamingDiarizationEngineConfig::debug,
                                        StreamingDiarizationInitDefaults::kDebug),
    StreamingDiarizationInitRows::RangedFloat("onset", &StreamingDiarizationEngineConfig::onset,
                                              StreamingDiarizationInitDefaults::kOnset, 0.0f, 1.0f),
    StreamingDiarizationInitRows::RangedFloat("offset", &StreamingDiarizationEngineConfig::offset,
                                              StreamingDiarizationInitDefaults::kOffset, 0.0f, 1.0f),
    StreamingDiarizationInitRows::NonNegativeWhole("padOnsetUs", &StreamingDiarizationEngineConfig::padOnsetUs,
                                                   StreamingDiarizationInitDefaults::kPadOnsetUs),
    StreamingDiarizationInitRows::NonNegativeWhole("padOffsetUs", &StreamingDiarizationEngineConfig::padOffsetUs,
                                                   StreamingDiarizationInitDefaults::kPadOffsetUs),
    StreamingDiarizationInitRows::SecondsFromMs("minDurationOnMs", &StreamingDiarizationEngineConfig::minDurationOn,
                                                StreamingDiarizationInitDefaults::kMinDurationOnMs / 1000.0f,
                                                /*zeroIsUnset=*/false),
    StreamingDiarizationInitRows::SecondsFromMs("minDurationOffMs", &StreamingDiarizationEngineConfig::minDurationOff,
                                                StreamingDiarizationInitDefaults::kMinDurationOffMs / 1000.0f,
                                                /*zeroIsUnset=*/false),
    StreamingDiarizationInitRows::Count("medianWindow", &StreamingDiarizationEngineConfig::medianWindow, 1,
                                        StreamingDiarizationInitDefaults::kMedianWindow),
    StreamingDiarizationInitRows::Count("chunkLen", &StreamingDiarizationEngineConfig::chunkLen, 1,
                                        StreamingDiarizationInitDefaults::kChunkLen),
    StreamingDiarizationInitRows::Count("rightContext", &StreamingDiarizationEngineConfig::rightContext, 0,
                                        StreamingDiarizationInitDefaults::kRightContext),
    StreamingDiarizationInitRows::Count("fifoLen", &StreamingDiarizationEngineConfig::fifoLen, 1,
                                        StreamingDiarizationInitDefaults::kFifoLen),
    StreamingDiarizationInitRows::Text("latencyPreset", &StreamingDiarizationEngineConfig::latencyPreset, ""),
};

/** The complete config, or the SoInitError of the first failure (rows first, then the model path). */
SoInitError ResolveStreamingDiarizationInit(const OptionMap& options, StreamingDiarizationEngineConfig* out);

/** The SoInitError of a failed engine load (invalid value, out of memory, provider, else load). */
inline SoInitError StreamingDiarizationLoadError(const StreamingDiarizationInitResult& result) {
  const std::string message = result.error.empty() ? "Streaming diarization engine load failed" : result.error;
  if (result.invalidArgument) return SoInitError::Invalid("", message);
  return SoLoadError(result.outOfMemory, result.providerFailed, message);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_DIARIZATION_STREAMING_INIT_H
