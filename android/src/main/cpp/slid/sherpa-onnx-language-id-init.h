/**
 * sherpa-onnx-language-id-init.h
 *
 * The one language identification init path of both platforms (the offline engine; its live
 * overload runs on the same engine). ResolveLanguageIdInit turns the options the caller sent (an
 * OptionMap, see common/init/SoInitRequest.h) into the complete engine config before anything is
 * released: the envelope, the option rows (kLanguageIdInitRows), the model kind (the model kind
 * table), the custom path validation or the model detection of an auto init (the quantization
 * included). Every failure is a SoInitError; kLanguageIdCodes turns it into the public code. The
 * bridges only convert, call the registry (common/init/SoEngineRegistry.h) and reject with the
 * code row.
 */

#ifndef SHERPA_ONNX_LANGUAGE_ID_INIT_H
#define SHERPA_ONNX_LANGUAGE_ID_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-language-id-init-defaults.h"
#include "sherpa-onnx-slid-wrapper.h"
#include "sherpa-onnx-model-detect.h"

namespace sherpaonnx {

/** The language identification codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kLanguageIdCodes{
    "LANGUAGE_ID_INVALID_ARGUMENT", "LANGUAGE_ID_INIT_FAILED",   "LANGUAGE_ID_OUT_OF_MEMORY",
    "LANGUAGE_ID_PROVIDER_FAILED",  "LANGUAGE_ID_INSTANCE_BUSY", "LANGUAGE_ID_INSTANCE_NOT_FOUND",
    "LANGUAGE_ID_DESTROY_FAILED",
};

using LanguageIdInitRows = SoInitRows<LanguageIdEngineConfig, LanguageIdModelKind>;

/**
 * The language identification options (public TS names = bridge keys): a new option is one row
 * here. Rules per kind in common/init/SoInitOptionTable.h: numThreads below 1 takes the default;
 * tailPaddings below -1 takes the default (-1); blank text takes the default.
 */
inline constexpr LanguageIdInitRows::Row kLanguageIdInitRows[] = {
    LanguageIdInitRows::Count("tailPaddings", &LanguageIdEngineConfig::tailPaddings, -1,
                              LanguageIdInitDefaults::kTailPaddings),
    LanguageIdInitRows::NumThreads(&LanguageIdEngineConfig::numThreads, LanguageIdInitDefaults::kNumThreads),
    LanguageIdInitRows::Provider(&LanguageIdEngineConfig::provider, LanguageIdInitDefaults::kProvider),
    LanguageIdInitRows::Debug(&LanguageIdEngineConfig::debug, LanguageIdInitDefaults::kDebug),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the language
 * identification rows; `modelPaths`: the path map of a custom init. The complete config, or the
 * SoInitError of the first failure (the option rows are checked before any model I/O).
 */
SoInitError ResolveLanguageIdInit(const OptionMap& options, const OptionMap& modelPaths,
                                  LanguageIdEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError LanguageIdLoadError(const SlidInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "Language identification engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_LANGUAGE_ID_INIT_H
