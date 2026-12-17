/**
 * sherpa-onnx-enhancement-init.h
 *
 * The one enhancement init path of both platforms, for the offline and the streaming engine.
 * ResolveEnhancementInit turns the options the caller sent (an OptionMap, see
 * common/init/SoInitRequest.h) into the complete engine config before anything is released: the
 * envelope, the option rows (kEnhancementInitRows), the model kind (the model kind table), the
 * custom path validation or the model detection of an auto init (the quantization included). Every
 * failure is a SoInitError; kEnhancementCodes turns it into the public code. The bridges only
 * convert, call the registry (common/init/SoEngineRegistry.h) and reject with the code row.
 */

#ifndef SHERPA_ONNX_ENHANCEMENT_INIT_H
#define SHERPA_ONNX_ENHANCEMENT_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-enhancement-init-defaults.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "sherpa-onnx-model-detect.h"

namespace sherpaonnx {

/** The enhancement codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kEnhancementCodes{
    "ENHANCEMENT_INVALID_ARGUMENT", "ENHANCEMENT_INIT_FAILED",   "ENHANCEMENT_OUT_OF_MEMORY",
    "ENHANCEMENT_PROVIDER_FAILED",  "ENHANCEMENT_INSTANCE_BUSY", "ENHANCEMENT_INSTANCE_NOT_FOUND",
    "ENHANCEMENT_DESTROY_FAILED",
};

using EnhancementInitRows = SoInitRows<EnhancementEngineConfig, EnhancementModelKind>;

/**
 * The enhancement options (public TS names = bridge keys): a new option is one row here. Rules per
 * kind in common/init/SoInitOptionTable.h: numThreads below 1 takes the default; blank text takes
 * the default.
 */
inline constexpr EnhancementInitRows::Row kEnhancementInitRows[] = {
    EnhancementInitRows::NumThreads(&EnhancementEngineConfig::numThreads, EnhancementInitDefaults::kNumThreads),
    EnhancementInitRows::Provider(&EnhancementEngineConfig::provider, EnhancementInitDefaults::kProvider),
    EnhancementInitRows::Debug(&EnhancementEngineConfig::debug, EnhancementInitDefaults::kDebug),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the enhancement rows;
 * `modelPaths`: the path map of a custom init. The complete config, or the SoInitError of the first
 * failure (the option rows are checked before any model I/O). The same for the offline and the
 * streaming engine.
 */
SoInitError ResolveEnhancementInit(const OptionMap& options, const OptionMap& modelPaths,
                                   EnhancementEngineConfig* out, bool streaming = false);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError EnhancementLoadError(const EnhancementInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "Enhancement engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ENHANCEMENT_INIT_H
