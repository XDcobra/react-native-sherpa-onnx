/**
 * sherpa-onnx-alignment-init.h
 *
 * The one alignment init path of both platforms. ResolveAlignmentInit turns the options the caller
 * sent (an OptionMap, see common/init/SoInitRequest.h) into the complete engine config before
 * anything is released: the envelope, the option rows (kAlignmentInitRows), the model kind (the
 * model kind table), the custom path validation or the model detection of an auto init (the
 * quantization included). An init without a model folder or model paths is an engine without a
 * model (proportional, estimated and vad need none). Every failure is a SoInitError;
 * kAlignmentCodes turns it into the public code. The bridges only convert, call the registry
 * (common/init/SoEngineRegistry.h) and reject with the code row.
 */

#ifndef SHERPA_ONNX_ALIGNMENT_INIT_H
#define SHERPA_ONNX_ALIGNMENT_INIT_H

#include "OptionMap.h"
#include "alignment-engine-config.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-alignment-init-defaults.h"

namespace sherpaonnx {

/** The alignment codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kAlignmentCodes{
    "ALIGNMENT_INVALID_ARGUMENT", "ALIGNMENT_INIT_FAILED",   "ALIGNMENT_OUT_OF_MEMORY",
    "ALIGNMENT_PROVIDER_FAILED",  "ALIGNMENT_INSTANCE_BUSY", "ALIGNMENT_INSTANCE_NOT_FOUND",
};

using AlignmentNoContext = int;
using AlignmentInitRows = SoInitRows<AlignmentEngineConfig, AlignmentNoContext>;

/**
 * The alignment options (public TS names = bridge keys): a new option is one row here. Rules per
 * kind in common/init/SoInitOptionTable.h: numThreads unset is 0 (ONNX Runtime's own choice) and a
 * set value must be a whole number >= 1 (PositiveWhole: 0 is not "the default" here); blank text
 * takes the default.
 */
inline constexpr AlignmentInitRows::Row kAlignmentInitRows[] = {
    AlignmentInitRows::PositiveWhole("numThreads", &AlignmentEngineConfig::numThreads,
                                     AlignmentInitDefaults::kNumThreads),
    AlignmentInitRows::Provider(&AlignmentEngineConfig::provider, AlignmentInitDefaults::kProvider),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the alignment rows;
 * `modelPaths`: the path map of a custom init (model, vocab). The complete config, or the
 * SoInitError of the first failure (the option rows are checked before any model I/O).
 */
SoInitError ResolveAlignmentInit(const OptionMap& options, const OptionMap& modelPaths,
                                 AlignmentEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError AlignmentLoadError(const AlignmentInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "alignment engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ALIGNMENT_INIT_H
