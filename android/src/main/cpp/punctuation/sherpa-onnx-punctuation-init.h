/**
 * sherpa-onnx-punctuation-init.h
 *
 * The one punctuation init path of both platforms, for the offline (CT-Transformer) and the
 * streaming (CNN-BiLSTM + BPE vocab) engine. ResolvePunctuation{Offline,Online}Init turn the
 * options the caller sent (an OptionMap, see common/init/SoInitRequest.h) into the complete
 * engine config before anything is released: the envelope, the option rows (kPunctuationInitRows),
 * the model kind (the model kind table), the custom path validation or the model detection of an
 * auto init (the quantization included). Every failure is a SoInitError; kPunctuationCodes turns
 * it into the public code. The bridges only convert, call the registry
 * (common/init/SoEngineRegistry.h) and reject with the code row.
 */

#ifndef SHERPA_ONNX_PUNCTUATION_INIT_H
#define SHERPA_ONNX_PUNCTUATION_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-punct-engine-wrapper.h"
#include "sherpa-onnx-punctuation-init-defaults.h"

namespace sherpaonnx {

/** The punctuation codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kPunctuationCodes{
    "PUNCTUATION_INVALID_ARGUMENT", "PUNCTUATION_INIT_FAILED",   "PUNCTUATION_OUT_OF_MEMORY",
    "PUNCTUATION_PROVIDER_FAILED",  "PUNCTUATION_INSTANCE_BUSY", "PUNCTUATION_INSTANCE_NOT_FOUND",
    "PUNCTUATION_DESTROY_FAILED",
};

using PunctuationOfflineInitRows = SoInitRows<PunctuationOfflineEngineConfig, PunctuationModelKind>;
using PunctuationOnlineInitRows = SoInitRows<PunctuationOnlineEngineConfig, PunctuationModelKind>;

/**
 * The punctuation options (public TS names = bridge keys), one table per engine config: a new
 * option is one row in each. Rules per kind in common/init/SoInitOptionTable.h: numThreads below
 * 1 takes the default; blank text takes the default.
 */
inline constexpr PunctuationOfflineInitRows::Row kPunctuationOfflineInitRows[] = {
    PunctuationOfflineInitRows::NumThreads(&PunctuationOfflineEngineConfig::numThreads,
                                           PunctuationInitDefaults::kNumThreads),
    PunctuationOfflineInitRows::Provider(&PunctuationOfflineEngineConfig::provider,
                                         PunctuationInitDefaults::kProvider),
    PunctuationOfflineInitRows::Debug(&PunctuationOfflineEngineConfig::debug, PunctuationInitDefaults::kDebug),
};
inline constexpr PunctuationOnlineInitRows::Row kPunctuationOnlineInitRows[] = {
    PunctuationOnlineInitRows::NumThreads(&PunctuationOnlineEngineConfig::numThreads,
                                          PunctuationInitDefaults::kNumThreads),
    PunctuationOnlineInitRows::Provider(&PunctuationOnlineEngineConfig::provider,
                                        PunctuationInitDefaults::kProvider),
    PunctuationOnlineInitRows::Debug(&PunctuationOnlineEngineConfig::debug, PunctuationInitDefaults::kDebug),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the punctuation rows;
 * `modelPaths`: the path map of a custom init. The complete config, or the SoInitError of the
 * first failure (the option rows are checked before any model I/O). The offline engine takes the
 * kind ct_transformer, the online one cnn_bilstm (a streaming layout).
 */
SoInitError ResolvePunctuationOfflineInit(const OptionMap& options, const OptionMap& modelPaths,
                                          PunctuationOfflineEngineConfig* out);
SoInitError ResolvePunctuationOnlineInit(const OptionMap& options, const OptionMap& modelPaths,
                                         PunctuationOnlineEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError PunctuationLoadError(const PunctuationInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "Punctuation engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_PUNCTUATION_INIT_H
