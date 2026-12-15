/**
 * sherpa-onnx-separation-init.h
 *
 * The one separation init path of both platforms (the offline engine; its live overload runs on the same engine).
 * ResolveSeparationInit turns the options the caller sent (an OptionMap, see
 * common/init/SoInitRequest.h) into the complete engine config before anything is released: the
 * envelope, the option rows (kSeparationInitRows), the model kind (the model kind table), the
 * custom path validation or the model detection of an auto init (the quantization included). Every
 * failure is a SoInitError; kSeparationCodes turns it into the public code. The bridges only
 * convert, call the registry (common/init/SoEngineRegistry.h) and reject with the code row.
 */

#ifndef SHERPA_ONNX_SEPARATION_INIT_H
#define SHERPA_ONNX_SEPARATION_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-separation-init-defaults.h"
#include "sherpa-onnx-separation-wrapper.h"
#include "sherpa-onnx-model-detect.h"

namespace sherpaonnx {

/** The separation codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kSeparationCodes{
    "SEPARATION_INVALID_ARGUMENT", "SEPARATION_INIT_FAILED",   "SEPARATION_OUT_OF_MEMORY",
    "SEPARATION_PROVIDER_FAILED",  "SEPARATION_INSTANCE_BUSY", "SEPARATION_INSTANCE_NOT_FOUND",
    "SEPARATION_DESTROY_FAILED",
};

using SeparationInitRows = SoInitRows<SeparationEngineConfig, SeparationModelKind>;

/**
 * The separation options (public TS names = bridge keys): a new option is one row here. Rules per
 * kind in common/init/SoInitOptionTable.h: numThreads below 1 takes the default; blank text takes
 * the default.
 */
inline constexpr SeparationInitRows::Row kSeparationInitRows[] = {
    SeparationInitRows::NumThreads(&SeparationEngineConfig::numThreads, SeparationInitDefaults::kNumThreads),
    SeparationInitRows::Provider(&SeparationEngineConfig::provider, SeparationInitDefaults::kProvider),
    SeparationInitRows::Debug(&SeparationEngineConfig::debug, SeparationInitDefaults::kDebug),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the separation rows;
 * `modelPaths`: the path map of a custom init. The complete config, or the SoInitError of the first
 * failure (the option rows are checked before any model I/O).
 */
SoInitError ResolveSeparationInit(const OptionMap& options, const OptionMap& modelPaths,
                                   SeparationEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError SeparationLoadError(const SeparationInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "Separation engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SEPARATION_INIT_H
