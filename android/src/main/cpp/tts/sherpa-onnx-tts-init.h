/**
 * sherpa-onnx-tts-init.h
 *
 * The one TTS init path of both platforms. ResolveTtsInit turns the options the caller sent (an
 * OptionMap, see common/init/SoInitRequest.h) into the complete engine config before anything is
 * released: the envelope, the option rows (kTtsInitRows), the model kind (the model kind table),
 * the custom path validation or the model detection of an auto init (the quantization
 * included), the lexicon of the pack (mechanisms only: an explicit `lexicon`, a
 * `lexiconLanguageId`, the Zipvoice join of every lexicon found) and acceptsText. Every failure
 * is a SoInitError; kTtsCodes (sherpa-onnx-tts-codes.h) turns it into the public code. The
 * bridges only convert, call the registry (common/init/SoEngineRegistry.h) and reject with the
 * code row.
 */

#ifndef SHERPA_ONNX_TTS_INIT_H
#define SHERPA_ONNX_TTS_INIT_H

#include "OptionMap.h"
#include "init/SoInitError.h"
#include "init/SoInitOptionTable.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-tts-codes.h"
#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-init-defaults.h"

#include <cstdint>
#include <limits>

namespace sherpaonnx {

using TtsInitRows = SoInitRows<TtsEngineConfig, TtsModelKind>;

/**
 * The TTS options (public TS names = bridge keys): a new TTS option is one row here. Rules per
 * kind in common/init/SoInitOptionTable.h: numThreads and maxNumSentences below 1 take the
 * default; silenceScale outside [0.01, 10], lengthScale <= 0 and a negative noise scale are invalid
 * options; blank text takes the default.
 */
inline constexpr TtsInitRows::Row kTtsInitRows[] = {
    TtsInitRows::NumThreads(&TtsEngineConfig::numThreads, TtsInitDefaults::kNumThreads),
    TtsInitRows::Provider(&TtsEngineConfig::provider, TtsInitDefaults::kProvider),
    TtsInitRows::Debug(&TtsEngineConfig::debug, TtsInitDefaults::kDebug),
    TtsInitRows::Count("maxNumSentences", &TtsEngineConfig::maxNumSentences, 1, TtsInitDefaults::kMaxNumSentences),
    TtsInitRows::RangedFloat("silenceScale", &TtsEngineConfig::silenceScale, TtsInitDefaults::kSilenceScale,
                             TtsInitDefaults::kSilenceScaleMin, TtsInitDefaults::kSilenceScaleMax),
    TtsInitRows::NonNegativeFloat("noiseScale", &TtsEngineConfig::noiseScale, TtsInitDefaults::kNoiseScale),
    TtsInitRows::NonNegativeFloat("noiseScaleW", &TtsEngineConfig::noiseScaleW, TtsInitDefaults::kNoiseScaleW),
    TtsInitRows::RangedFloat("lengthScale", &TtsEngineConfig::lengthScale, TtsInitDefaults::kLengthScale, 0.0f,
                             std::numeric_limits<float>::max(), /*minExclusive=*/true),
    TtsInitRows::Text("ruleFsts", &TtsEngineConfig::ruleFsts, ""),
    TtsInitRows::Text("ruleFars", &TtsEngineConfig::ruleFars, ""),
    TtsInitRows::Text("lexicon", &TtsEngineConfig::lexicon, ""),
    TtsInitRows::Text("lexiconLanguageId", &TtsEngineConfig::lexiconLanguageId, ""),
};

/**
 * `options`: the envelope (initMode, modelDir, modelType, quantization) and the TTS rows;
 * `modelPaths`: the path map of a custom init. The complete config (the request kept in it for
 * the update), or the SoInitError of the first failure (the option rows are checked before any
 * model I/O).
 */
SoInitError ResolveTtsInit(const OptionMap& options, const OptionMap& modelPaths, TtsEngineConfig* out);

/**
 * The noise / length overrides of updateTtsParams: a key that is absent clears the option (the
 * engine default), a NaN keeps the value of the running engine, a number sets it.
 */
SoInitError ResolveTtsParamsUpdate(const TtsEngineConfig& current, const OptionMap& overrides, TtsEngineConfig* out);

/** The SoInitError of a failed engine load (out of memory, provider, else load). */
inline SoInitError TtsLoadError(const TtsInitializeResult& result) {
  return SoLoadError(result.outOfMemory, result.providerFailed,
                     result.error.empty() ? "TTS engine load failed" : result.error);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_TTS_INIT_H
