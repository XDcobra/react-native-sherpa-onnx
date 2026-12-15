/**
 * sherpa-onnx-kws-init.h
 *
 * The one keyword spotting init path of both platforms. ResolveKwsInit turns the options the
 * caller sent (an OptionMap, see common/OptionMap.h) into the complete engine config before
 * anything is released: the option rows (kKwsInitRows) and the five required model paths (the TS
 * layer resolves a model source or a custom config to the files, the quantization of an auto
 * source is applied by that detection, so the init detects no model). Every failure is a
 * SoInitError; kKwsCodes turns it into the public code. The bridges only convert, call the
 * registry (common/init/SoEngineRegistry.h) and reject with the code row. Header-only apart from
 * Resolve.
 */

#ifndef SHERPA_ONNX_KWS_INIT_H
#define SHERPA_ONNX_KWS_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-kws-init-defaults.h"

#include <cstdint>
#include <string>

namespace sherpaonnx {

/** The resolved config the engine loads from (no clamping happens after Resolve). */
struct KwsEngineConfig {
  std::string encoder;
  std::string decoder;
  std::string joiner;
  std::string tokens;
  std::string keywordsFile;
  float keywordsScore = KwsInitDefaults::kKeywordsScore;
  float keywordsThreshold = KwsInitDefaults::kKeywordsThreshold;
  int32_t numTrailingBlanks = KwsInitDefaults::kNumTrailingBlanks;
  int32_t maxActivePaths = KwsInitDefaults::kMaxActivePaths;
  int32_t numThreads = KwsInitDefaults::kNumThreads;
  std::string provider = KwsInitDefaults::kProvider;
  bool debug = KwsInitDefaults::kDebug;
};

/** The KWS codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kKwsCodes{
    "KWS_INVALID_ARGUMENT", "KWS_INIT_FAILED",   "KWS_OUT_OF_MEMORY",
    "KWS_PROVIDER_FAILED",  "KWS_INSTANCE_BUSY", "KWS_INSTANCE_NOT_FOUND",
    "KWS_DESTROY_FAILED",
};

using KwsNoContext = int;
using KwsInitRows = SoInitRows<KwsEngineConfig, KwsNoContext>;

/**
 * The keyword spotting options (public TS names = bridge keys): a new option is one row here. The
 * paths are required (checked by Resolve after the rows). Rules per kind in
 * common/init/SoInitOptionTable.h: a count below its minimum takes the default; blank text takes
 * the default; keywordsScore / keywordsThreshold are passed through as given.
 */
inline constexpr KwsInitRows::Row kKwsInitRows[] = {
    KwsInitRows::Text("encoder", &KwsEngineConfig::encoder, ""),
    KwsInitRows::Text("decoder", &KwsEngineConfig::decoder, ""),
    KwsInitRows::Text("joiner", &KwsEngineConfig::joiner, ""),
    KwsInitRows::Text("tokens", &KwsEngineConfig::tokens, ""),
    KwsInitRows::Text("keywords", &KwsEngineConfig::keywordsFile, ""),
    KwsInitRows::Float("keywordsScore", &KwsEngineConfig::keywordsScore, KwsInitDefaults::kKeywordsScore),
    KwsInitRows::Float("keywordsThreshold", &KwsEngineConfig::keywordsThreshold,
                       KwsInitDefaults::kKeywordsThreshold),
    KwsInitRows::Count("numTrailingBlanks", &KwsEngineConfig::numTrailingBlanks, 0,
                       KwsInitDefaults::kNumTrailingBlanks),
    KwsInitRows::Count("maxActivePaths", &KwsEngineConfig::maxActivePaths, 1, KwsInitDefaults::kMaxActivePaths),
    KwsInitRows::NumThreads(&KwsEngineConfig::numThreads, KwsInitDefaults::kNumThreads),
    KwsInitRows::Provider(&KwsEngineConfig::provider, KwsInitDefaults::kProvider),
    KwsInitRows::Debug(&KwsEngineConfig::debug, KwsInitDefaults::kDebug),
};

/**
 * `options`: the option rows and the required paths; `modelPaths` is unused (the paths are
 * options). The complete config, or the SoInitError of the first failure (the option rows are
 * checked before the paths).
 */
SoInitError ResolveKwsInit(const OptionMap& options, const OptionMap& modelPaths, KwsEngineConfig* out);

/** True when the resolved config holds every invariant the engine relies on; else `*error`. */
bool KwsEngineConfigInvariants(const KwsEngineConfig& config, std::string* error);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError KwsLoadError(bool outOfMemory, bool providerFailed, const std::string& error) {
  return SoLoadError(outOfMemory, providerFailed, error.empty() ? "Keyword spotting engine load failed" : error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_KWS_INIT_H
