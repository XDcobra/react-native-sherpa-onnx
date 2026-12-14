/**
 * sherpa-onnx-stt-init.h
 *
 * The one offline STT init path of both platforms. ResolveSttInit turns the options the caller
 * sent (an OptionMap, see common/init/SoInitRequest.h) into the complete engine config before
 * anything is released: the envelope, the option rows (kSttInitRows), the model option blocks,
 * the model kind (the model kind table), the custom path validation or the model detection of an
 * auto init (the quantization included), the QNN file rule. Every failure is a SoInitError;
 * kSttCodes (sherpa-onnx-stt-codes.h) turns it into the public code. The bridges only convert,
 * call the registry (common/init/SoEngineRegistry.h) and reject with the code row.
 *
 * The value and kind checks of the text options (modeling unit, BPE vocabulary, hotwords for the
 * kind, the hotwords file; CheckSttTextOptions) also run here, as an invalid option. What stays in
 * SttWrapper::initialize (the load): the provider attempt list, the QNN pre-check, apply, library
 * pin and prepare hint, the transducer metadata guard.
 *
 * setConfig changes decodingMethod, maxActivePaths, hotwordsFile, hotwordsScore, blankPenalty,
 * ruleFsts and ruleFars after init; ResolveSttSetConfig reads them with the same scalar rules.
 */

#ifndef SHERPA_ONNX_STT_INIT_H
#define SHERPA_ONNX_STT_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-stt-codes.h"
#include "sherpa-onnx-stt-engine-wrapper.h"
#include "sherpa-onnx-stt-init-defaults.h"
#include "sherpa-onnx-stt-model-options.h"
#include "sherpa-onnx-stt-text-options.h"

#include <cstdint>
#include <string>
#include <vector>

namespace sherpaonnx {

/** Everything the offline engine needs, resolved: the rows write straight into it. */
struct SttEngineConfig {
  // Rows (kSttInitRows).
  int32_t numThreads = SttInitDefaults::kNumThreads;
  std::string provider = SttInitDefaults::kProvider;
  bool debug = SttInitDefaults::kDebug;
  float hotwordsScore = SttInitDefaults::kHotwordsScore;
  float dither = SttInitDefaults::kDither;
  std::string hotwordsFile;
  std::string ruleFsts;
  std::string ruleFars;
  /** How hotwords are tokenized ("cjkchar", "bpe", "cjkchar+bpe"; empty: follow the model). */
  std::string modelingUnit;
  std::string bpeVocab;

  // The model.
  SttModelKind kind = SttModelKind::kUnknown;
  /** The type the init reports (the first detected model of an auto init, else the kind literal). */
  std::string modelType;
  /** The model directory of an auto init; empty for a custom one. */
  std::string modelDir;
  bool custom = false;
  SttModelPaths paths;
  ParsedSttModelOptions modelOptions;
  std::vector<DetectedModel> detectedModels;
};

using SttInitRows = SoInitRows<SttEngineConfig, SttModelKind>;

/**
 * The offline STT options (public TS names = bridge keys): a new option is one row here. Rules
 * per kind in common/init/SoInitOptionTable.h: numThreads below 1 takes the default; hotwordsScore
 * keeps negative values; a negative dither is an invalid option. The decodingMethod, maxActivePaths
 * and blankPenalty of the public API are setConfig options, not init options.
 */
inline constexpr SttInitRows::Row kSttInitRows[] = {
    SttInitRows::NumThreads(&SttEngineConfig::numThreads, SttInitDefaults::kNumThreads),
    SttInitRows::Provider(&SttEngineConfig::provider, SttInitDefaults::kProvider),
    SttInitRows::Debug(&SttEngineConfig::debug, SttInitDefaults::kDebug),
    SttInitRows::Float("hotwordsScore", &SttEngineConfig::hotwordsScore, SttInitDefaults::kHotwordsScore),
    SttInitRows::NonNegativeFloat("dither", &SttEngineConfig::dither, SttInitDefaults::kDither),
    SttInitRows::Text("hotwordsFile", &SttEngineConfig::hotwordsFile, ""),
    SttInitRows::Text("ruleFsts", &SttEngineConfig::ruleFsts, ""),
    SttInitRows::Text("ruleFars", &SttEngineConfig::ruleFars, ""),
    SttInitRows::Text("modelingUnit", &SttEngineConfig::modelingUnit, ""),
    SttInitRows::Text("bpeVocab", &SttEngineConfig::bpeVocab, ""),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the STT rows;
 * `modelPaths`: the path map of a custom init; `modelOptions`: the per-model blocks (an empty
 * block is an absent one). The complete config, or the SoInitError of the first failure (the
 * option rows and the model options are checked before any model I/O).
 */
SoInitError ResolveSttInit(const OptionMap& options, const OptionMap& modelPaths,
                           const SttModelOptionBlocks& modelOptions, SttEngineConfig* out);

/** What a resolved config must satisfy; "" when it does. The wrapper rejects a config that does not. */
inline std::string SttEngineConfigInvariants(const SttEngineConfig& config) {
  if (config.kind == SttModelKind::kUnknown) return "the STT engine config has no model kind";
  if (!OfflineConfigSupportsKind(config.kind)) return "the STT engine config has a model kind without an offline config";
  if (config.numThreads < 1) return "the STT engine config needs numThreads >= 1";
  if (config.provider.empty()) return "the STT engine config needs a provider";
  return "";
}

/** The SoInitError of a failed engine load (invalid path rule, out of memory, provider, else load). */
SoInitError SttLoadError(const SttInitializeResult& result);

/**
 * The setConfig options as the engine takes them: only what the caller set is present. A
 * decodingMethod that is blank and a maxActivePaths below 1 are not applied; a hotwordsFile,
 * ruleFsts or ruleFars of "" clears it; hotwordsScore and blankPenalty keep negative values.
 */
SoInitError ResolveSttSetConfig(const OptionMap& options, SttRuntimeConfigOptions* out);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_STT_INIT_H
