/**
 * sherpa-onnx-online-stt-init-defaults.h
 *
 * The single source of the streaming (online) STT init defaults. The option rows
 * (kOnlineSttInitRows in sherpa-onnx-online-stt-init.h) and the engine config
 * (OnlineSttEngineConfig) take their defaults from here; the bridges (Kotlin, ObjC++) hold no
 * literal, so Android and iOS cannot drift. The TS docs (streamingTypes.ts) state the same
 * values; a jest guard compares them with this file. Header-only.
 *
 * Rules (the row kinds of common/init/SoInitOptionTable.h):
 * - an option the caller did not set takes its default; an empty or blank string too;
 * - a whole-number option below 1 (maxActivePaths, numThreads) takes its default;
 * - a rule time below 0 takes its default, and so does 0 for rule1/rule2 min trailing silence and
 *   rule3 min utterance length, because sherpa-onnx has no "off" for them (a 0 s rule would end a
 *   segment on any silence); rule times cross the bridge in milliseconds and are converted once;
 * - hotwordsScore and blankPenalty are passed through as given, negative values included;
 * - a number that is not finite, a whole-number option that is not whole (1.5, no rounding) or
 *   outside the 32-bit range, a number a float cannot hold (beyond FLT_MAX) and a negative dither
 *   are invalid options that name the key.
 *
 * The sherpa-onnx CXX API applies only enableEndpoint, rule1_min_trailing_silence,
 * rule2_min_trailing_silence and rule3_min_utterance_length; the other rule fields are accepted
 * and kept in OnlineSttEngineConfig but have no runtime effect. dither is accepted likewise.
 */

#ifndef SHERPA_ONNX_ONLINE_STT_INIT_DEFAULTS_H
#define SHERPA_ONNX_ONLINE_STT_INIT_DEFAULTS_H

#include "StreamingChunkSize.h"

#include <cstdint>

namespace sherpaonnx {

struct OnlineSttEndpointRuleDefaults {
  bool mustContainNonSilence;
  float minTrailingSilenceSeconds;
  float minUtteranceLengthSeconds;
};

struct OnlineSttInitDefaults {
  static constexpr const char* kModelType = "transducer";
  static constexpr bool kEnableEndpoint = true;
  static constexpr const char* kDecodingMethod = "greedy_search";
  static constexpr int32_t kMaxActivePaths = 4;
  static constexpr float kHotwordsScore = 1.5f;
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr float kDither = 0.0f;
  static constexpr float kBlankPenalty = 0.0f;
  static constexpr bool kDebug = false;
  static constexpr OnlineSttEndpointRuleDefaults kRule1 = {false, 2.4f, 0.f};
  static constexpr OnlineSttEndpointRuleDefaults kRule2 = {true, 1.4f, 0.f};
  static constexpr OnlineSttEndpointRuleDefaults kRule3 = {false, 0.f, 20.f};
};

/** Samples per drain of a streaming STT pipeline. */
constexpr int32_t kOnlineSttChunkSizeDefault = 6400;

/** The chunk size a pipeline start uses (see StreamingChunkSize.h); false when rejected. */
inline bool ResolveOnlineSttChunkSize(double requested, int32_t sampleRate, int32_t* out) {
  return ResolveStreamingChunkSize(requested, kOnlineSttChunkSizeDefault, sampleRate, out);
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ONLINE_STT_INIT_DEFAULTS_H
