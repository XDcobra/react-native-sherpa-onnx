/**
 * sherpa-onnx-tts-generation-options.h
 *
 * The one parser of the per-call TTS generation options of both platforms (a batch synthesis, a
 * streaming run, a live pipeline segment). ResolveTtsGenerationOptions turns what the caller
 * sent (an OptionMap, an `extra` OptionMap) into TtsGenerationOptions with the shared rules:
 *
 * - sid, speed, silenceScale, numSteps: unset takes the default (sherpa-onnx-tts-init-defaults.h);
 *   a value of the wrong type, not finite, not whole (sid, numSteps) or outside its range
 *   (speed > 0, silenceScale in [0.01, 10], numSteps >= 1) is TTS_INVALID_ARGUMENT naming the key.
 *   sid is any whole number (no range here: a speaker id the model does not have is the engine's
 *   decision at run time, not an option rule).
 * - lang: the top-level `lang` wins over `extra.lang`, on every path (clone or not).
 * - extra: strings stay, numbers and booleans become their text ("5", "0.5", "1" / "0"), any
 *   other type is TTS_INVALID_ARGUMENT naming `extra.<key>`.
 * - silenceScale applies to every path: a caller that sets it gets it (a clone path and the
 *   GenerationConfig path); one that does not gets the init level of the engine.
 * - the model type policy (numSteps support, voice cloning) answers with its public codes.
 *
 * The bridges only convert (Kotlin / ObjC to OptionMap, the phoneme / token arrays), lease the
 * engine and call this once per entry point. Header + cpp, no sherpa headers.
 */

#ifndef SHERPA_ONNX_TTS_GENERATION_OPTIONS_H
#define SHERPA_ONNX_TTS_GENERATION_OPTIONS_H

#include "OptionMap.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-init-defaults.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpaonnx {

/** Where the options are used: a batch / streamed synthesis of a buffer, or a live pipeline. */
enum class TtsGenerationMode { kBatch, kLivePipeline };

/** A failed resolve: the public code and a message (empty code: no failure). */
struct TtsGenerationError {
  std::string code;
  std::string message;
  bool failed() const { return !code.empty(); }
};

struct TtsGenerationOptions {
  int32_t sid = TtsInitDefaults::kSid;
  float speed = TtsInitDefaults::kSpeed;
  /** The caller's value; `silenceScaleSet` false means the engine's init level applies. */
  float silenceScale = TtsInitDefaults::kSilenceScale;
  bool silenceScaleSet = false;
  bool applyNumSteps = false;
  int32_t numSteps = TtsInitDefaults::kNumSteps;
  /** The offline audio buffer of the voice clone reference; "" for no clone. */
  std::string referenceAudioBufferId;
  std::string referenceText;
  /** `extra` as text, the top-level `lang` merged in (it wins). */
  std::unordered_map<std::string, std::string> extra;
  /** Set by the bridge from its arrays (an OptionMap holds scalars only). */
  std::vector<std::vector<int32_t>> phonemeCodepoints;
  std::vector<std::vector<std::string>> tokens;

  bool hasVoiceClone() const { return !referenceAudioBufferId.empty(); }
  bool hasPhonemeInput() const { return !phonemeCodepoints.empty() || !tokens.empty(); }
};

/**
 * `options`: sid, speed, silenceScale, numSteps, lang, referenceAudioBufferId, referenceText
 * (other keys, such as operationId, are ignored); `extra`: the extra map. `kind`: the model type
 * of the engine the call runs on (the policy below).
 */
TtsGenerationError ResolveTtsGenerationOptions(const OptionMap& options, const OptionMap& extra, TtsModelKind kind,
                                               TtsGenerationMode mode, TtsGenerationOptions* out);

/**
 * The options of the engine call, or nullopt for the plain path (no clone, no extra, no
 * numSteps, no silenceScale, no phonemes / tokens). `engineSilenceScale`: the init level of the
 * engine, used when the caller did not set silenceScale. The reference PCM of a voice clone is
 * attached by the bridge (it holds the buffer lease).
 */
std::optional<VoiceCloneOptions> MakeTtsVoiceCloneOptions(const TtsGenerationOptions& generation,
                                                          float engineSilenceScale);

/** The text of a number as `extra` carries it ("5", "0.5"): the shortest form that reads back. */
std::string TtsExtraNumberText(double value);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_TTS_GENERATION_OPTIONS_H
