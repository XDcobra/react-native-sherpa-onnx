/**
 * sherpa-onnx-online-stt-init.h
 *
 * The one streaming STT init path of both platforms. ResolveOnlineSttInit turns the options the
 * caller sent (an OptionMap, see common/init/SoInitRequest.h) into the complete engine config
 * before anything is released: the envelope, the option rows (kOnlineSttInitRows), the model kind
 * (the model kind table), the custom path validation or the directory scan of an auto init (the
 * quantization included) and the QNN file rule. Every failure is a SoInitError; kSttCodes
 * (sherpa-onnx-stt-codes.h) turns it into the public code. The bridges only convert, call the
 * registry (common/init/SoEngineRegistry.h) and reject with the code row.
 *
 * What stays in OnlineSttWrapper::initialize (the load): the encoder metadata guards, the
 * provider attempt list, the QNN pre-check, apply, library pin and prepare hint.
 */

#ifndef SHERPA_ONNX_ONLINE_STT_INIT_H
#define SHERPA_ONNX_ONLINE_STT_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "sherpa-onnx-online-stt-init-defaults.h"
#include "sherpa-onnx-stt-codes.h"
#include "sherpa-onnx-validate-online-stt.h"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace sherpaonnx {

/** Everything the streaming engine needs, resolved: the rows write straight into it. */
struct OnlineSttEngineConfig {
  // Rows (kOnlineSttInitRows).
  int32_t numThreads = OnlineSttInitDefaults::kNumThreads;
  std::string provider = OnlineSttInitDefaults::kProvider;
  bool debug = OnlineSttInitDefaults::kDebug;
  bool enableEndpoint = OnlineSttInitDefaults::kEnableEndpoint;
  std::string decodingMethod = OnlineSttInitDefaults::kDecodingMethod;
  int32_t maxActivePaths = OnlineSttInitDefaults::kMaxActivePaths;
  float hotwordsScore = OnlineSttInitDefaults::kHotwordsScore;
  float blankPenalty = OnlineSttInitDefaults::kBlankPenalty;
  float dither = OnlineSttInitDefaults::kDither;
  bool rule1MustContainNonSilence = OnlineSttInitDefaults::kRule1.mustContainNonSilence;
  float rule1MinTrailingSilenceSeconds = OnlineSttInitDefaults::kRule1.minTrailingSilenceSeconds;
  float rule1MinUtteranceLengthSeconds = OnlineSttInitDefaults::kRule1.minUtteranceLengthSeconds;
  bool rule2MustContainNonSilence = OnlineSttInitDefaults::kRule2.mustContainNonSilence;
  float rule2MinTrailingSilenceSeconds = OnlineSttInitDefaults::kRule2.minTrailingSilenceSeconds;
  float rule2MinUtteranceLengthSeconds = OnlineSttInitDefaults::kRule2.minUtteranceLengthSeconds;
  bool rule3MustContainNonSilence = OnlineSttInitDefaults::kRule3.mustContainNonSilence;
  float rule3MinTrailingSilenceSeconds = OnlineSttInitDefaults::kRule3.minTrailingSilenceSeconds;
  float rule3MinUtteranceLengthSeconds = OnlineSttInitDefaults::kRule3.minUtteranceLengthSeconds;
  std::string hotwordsFile;
  std::string ruleFsts;
  std::string ruleFars;
  /** How hotwords are tokenized ("cjkchar", "bpe", "cjkchar+bpe"; empty: follow the model). */
  std::string modelingUnit;
  std::string bpeVocab;

  // The model.
  OnlineSttModelKind kind = OnlineSttModelKind::kUnknown;
  /** The canonical type literal of `kind`. */
  std::string modelType;
  /** The model directory of an auto init; empty for a custom one. */
  std::string modelDir;
  bool custom = false;
  /** Role -> file: encoder, decoder, joiner, tokens, model, bpeVocab and the qnn* context binaries. */
  std::unordered_map<std::string, std::string> paths;
};

using OnlineSttInitRows = SoInitRows<OnlineSttEngineConfig, OnlineSttModelKind>;

/**
 * The streaming STT options (public TS names = bridge keys): a new option is one row here. Rules
 * per kind in common/init/SoInitOptionTable.h; the header sherpa-onnx-online-stt-init-defaults.h
 * lists them for this init.
 */
inline constexpr OnlineSttInitRows::Row kOnlineSttInitRows[] = {
    OnlineSttInitRows::NumThreads(&OnlineSttEngineConfig::numThreads, OnlineSttInitDefaults::kNumThreads),
    OnlineSttInitRows::Provider(&OnlineSttEngineConfig::provider, OnlineSttInitDefaults::kProvider),
    OnlineSttInitRows::Debug(&OnlineSttEngineConfig::debug, OnlineSttInitDefaults::kDebug),
    OnlineSttInitRows::Bool("enableEndpoint", &OnlineSttEngineConfig::enableEndpoint,
                            OnlineSttInitDefaults::kEnableEndpoint),
    OnlineSttInitRows::Text("decodingMethod", &OnlineSttEngineConfig::decodingMethod,
                            OnlineSttInitDefaults::kDecodingMethod),
    OnlineSttInitRows::Count("maxActivePaths", &OnlineSttEngineConfig::maxActivePaths, 1,
                             OnlineSttInitDefaults::kMaxActivePaths),
    OnlineSttInitRows::Float("hotwordsScore", &OnlineSttEngineConfig::hotwordsScore,
                             OnlineSttInitDefaults::kHotwordsScore),
    OnlineSttInitRows::Float("blankPenalty", &OnlineSttEngineConfig::blankPenalty,
                             OnlineSttInitDefaults::kBlankPenalty),
    OnlineSttInitRows::NonNegativeFloat("dither", &OnlineSttEngineConfig::dither, OnlineSttInitDefaults::kDither),
    OnlineSttInitRows::Bool("rule1MustContainNonSilence", &OnlineSttEngineConfig::rule1MustContainNonSilence,
                            OnlineSttInitDefaults::kRule1.mustContainNonSilence),
    OnlineSttInitRows::SecondsFromMs("rule1MinTrailingSilenceMs", &OnlineSttEngineConfig::rule1MinTrailingSilenceSeconds,
                                     OnlineSttInitDefaults::kRule1.minTrailingSilenceSeconds, /*zeroIsUnset=*/true),
    OnlineSttInitRows::SecondsFromMs("rule1MinUtteranceLengthMs", &OnlineSttEngineConfig::rule1MinUtteranceLengthSeconds,
                                     OnlineSttInitDefaults::kRule1.minUtteranceLengthSeconds, /*zeroIsUnset=*/false),
    OnlineSttInitRows::Bool("rule2MustContainNonSilence", &OnlineSttEngineConfig::rule2MustContainNonSilence,
                            OnlineSttInitDefaults::kRule2.mustContainNonSilence),
    OnlineSttInitRows::SecondsFromMs("rule2MinTrailingSilenceMs", &OnlineSttEngineConfig::rule2MinTrailingSilenceSeconds,
                                     OnlineSttInitDefaults::kRule2.minTrailingSilenceSeconds, /*zeroIsUnset=*/true),
    OnlineSttInitRows::SecondsFromMs("rule2MinUtteranceLengthMs", &OnlineSttEngineConfig::rule2MinUtteranceLengthSeconds,
                                     OnlineSttInitDefaults::kRule2.minUtteranceLengthSeconds, /*zeroIsUnset=*/false),
    OnlineSttInitRows::Bool("rule3MustContainNonSilence", &OnlineSttEngineConfig::rule3MustContainNonSilence,
                            OnlineSttInitDefaults::kRule3.mustContainNonSilence),
    OnlineSttInitRows::SecondsFromMs("rule3MinTrailingSilenceMs", &OnlineSttEngineConfig::rule3MinTrailingSilenceSeconds,
                                     OnlineSttInitDefaults::kRule3.minTrailingSilenceSeconds, /*zeroIsUnset=*/false),
    OnlineSttInitRows::SecondsFromMs("rule3MinUtteranceLengthMs", &OnlineSttEngineConfig::rule3MinUtteranceLengthSeconds,
                                     OnlineSttInitDefaults::kRule3.minUtteranceLengthSeconds, /*zeroIsUnset=*/true),
    OnlineSttInitRows::Text("hotwordsFile", &OnlineSttEngineConfig::hotwordsFile, ""),
    OnlineSttInitRows::Text("ruleFsts", &OnlineSttEngineConfig::ruleFsts, ""),
    OnlineSttInitRows::Text("ruleFars", &OnlineSttEngineConfig::ruleFars, ""),
    OnlineSttInitRows::Text("modelingUnit", &OnlineSttEngineConfig::modelingUnit, ""),
    OnlineSttInitRows::Text("bpeVocab", &OnlineSttEngineConfig::bpeVocab, ""),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the rows;
 * `modelPaths`: the path map of a custom init. An unset or blank modelType is
 * OnlineSttInitDefaults::kModelType (the TS API resolves "auto" to a concrete streaming type
 * before it calls). The complete config, or the SoInitError of the first failure (the option
 * rows are checked before any model I/O).
 */
SoInitError ResolveOnlineSttInit(const OptionMap& options, const OptionMap& modelPaths, OnlineSttEngineConfig* out);

/** What a resolved config must satisfy; "" when it does. The wrapper rejects a config that does not. */
inline std::string OnlineSttEngineConfigInvariants(const OnlineSttEngineConfig& config) {
  if (config.kind == OnlineSttModelKind::kUnknown) return "the streaming STT engine config has no model kind";
  if (config.numThreads < 1) return "the streaming STT engine config needs numThreads >= 1";
  if (config.provider.empty()) return "the streaming STT engine config needs a provider";
  if (config.paths.empty()) return "the streaming STT engine config has no model paths";
  return "";
}

/** The SoInitError of a failed engine load (invalid path rule, out of memory, provider, else load). */
SoInitError OnlineSttLoadError(const OnlineSttInitResult& result);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ONLINE_STT_INIT_H
