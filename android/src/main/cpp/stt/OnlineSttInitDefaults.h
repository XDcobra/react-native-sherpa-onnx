/**
 * OnlineSttInitDefaults.h
 *
 * The single source of the streaming (online) STT init defaults. The bridges (Kotlin, ObjC++)
 * pass only what the caller set (an OnlineSttInitRequest: absent = unset) and the wrapper calls
 * ResolveOnlineSttInit once, so Android and iOS cannot drift. The TS docs (streamingTypes.ts)
 * state the same values; a jest guard compares them with this file. Header-only.
 *
 * Unset rules:
 * - a field the caller did not set takes its default;
 * - a number that is not finite takes its default, and so does a negative number where a
 *   negative value has no meaning (every rule time, maxActivePaths, numThreads, dither);
 * - rule1/rule2 min trailing silence and rule3 min utterance length of 0 also take the default,
 *   because sherpa-onnx has no "off" for them (a 0 s rule would end a segment on any silence);
 * - an empty or blank string takes its default.
 * Rule times cross the bridge in milliseconds and are converted once here.
 *
 * The sherpa-onnx CXX API applies only enableEndpoint, rule1_min_trailing_silence,
 * rule2_min_trailing_silence and rule3_min_utterance_length; the other rule fields are accepted
 * and kept in OnlineSttInitSettings but have no runtime effect.
 */

#ifndef SHERPA_ONNX_ONLINE_STT_INIT_DEFAULTS_H
#define SHERPA_ONNX_ONLINE_STT_INIT_DEFAULTS_H

#include "OptionMap.h"
#include "StreamingChunkSize.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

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
  static constexpr float kDither = 0.f;
  static constexpr float kBlankPenalty = 0.f;
  static constexpr bool kDebug = false;
  static constexpr OnlineSttEndpointRuleDefaults kRule1 = {false, 2.4f, 0.f};
  static constexpr OnlineSttEndpointRuleDefaults kRule2 = {true, 1.4f, 0.f};
  static constexpr OnlineSttEndpointRuleDefaults kRule3 = {false, 0.f, 20.f};
};

/** Samples per drain of a streaming STT pipeline. */
constexpr int32_t kOnlineSttChunkSizeDefault = 6400;

/** The chunk size a pipeline start uses; unset or <= 0 gives the default. */
inline int32_t ResolveOnlineSttChunkSize(double requested) {
  return ResolveStreamingChunkSize(requested, kOnlineSttChunkSizeDefault);
}

/** What the caller set: a nullopt field is unset. Paths and the modeling unit are plain strings ("" = none). */
struct OnlineSttInitRequest {
  std::optional<std::string> modelType;
  std::optional<bool> enableEndpoint;
  std::optional<std::string> decodingMethod;
  std::optional<double> maxActivePaths;
  std::optional<double> hotwordsScore;
  std::optional<double> numThreads;
  std::optional<std::string> provider;
  std::optional<double> dither;
  std::optional<double> blankPenalty;
  std::optional<bool> debug;
  std::optional<bool> rule1MustContainNonSilence;
  std::optional<double> rule1MinTrailingSilenceMs;
  std::optional<double> rule1MinUtteranceLengthMs;
  std::optional<bool> rule2MustContainNonSilence;
  std::optional<double> rule2MinTrailingSilenceMs;
  std::optional<double> rule2MinUtteranceLengthMs;
  std::optional<bool> rule3MustContainNonSilence;
  std::optional<double> rule3MinTrailingSilenceMs;
  std::optional<double> rule3MinUtteranceLengthMs;
  std::string hotwordsFile;
  std::string ruleFsts;
  std::string ruleFars;
  std::string modelingUnit;
  std::string bpeVocab;
};

struct OnlineSttEndpointRuleSettings {
  bool mustContainNonSilence = false;
  float minTrailingSilenceSeconds = 0.f;
  float minUtteranceLengthSeconds = 0.f;
};

/** The request with every default applied. */
struct OnlineSttInitSettings {
  std::string modelType;
  bool enableEndpoint = false;
  std::string decodingMethod;
  int32_t maxActivePaths = 0;
  float hotwordsScore = 0.f;
  int32_t numThreads = 0;
  std::string provider;
  float dither = 0.f;
  float blankPenalty = 0.f;
  bool debug = false;
  OnlineSttEndpointRuleSettings rule1;
  OnlineSttEndpointRuleSettings rule2;
  OnlineSttEndpointRuleSettings rule3;
  std::string hotwordsFile;
  std::string ruleFsts;
  std::string ruleFars;
  std::string modelingUnit;
  std::string bpeVocab;
};

namespace online_stt_init_detail {

inline std::string Trimmed(const std::string& v) {
  const char* ws = " \t\r\n";
  const size_t b = v.find_first_not_of(ws);
  if (b == std::string::npos) return "";
  return v.substr(b, v.find_last_not_of(ws) - b + 1);
}

inline std::string TextOr(const std::optional<std::string>& v, const char* fallback) {
  if (!v.has_value()) return fallback;
  const std::string t = Trimmed(*v);
  return t.empty() ? std::string(fallback) : t;
}

/** A finite number >= `minimum`, else nullopt (unset). */
inline std::optional<double> Usable(const std::optional<double>& v, double minimum) {
  if (!v.has_value() || !std::isfinite(*v) || *v < minimum) return std::nullopt;
  return v;
}

inline float SecondsOr(const std::optional<double>& ms, float fallback, bool zeroIsUnset) {
  const std::optional<double> u = Usable(ms, 0.0);
  if (!u.has_value() || (zeroIsUnset && *u <= 0.0)) return fallback;
  return static_cast<float>(*u / 1000.0);
}

inline OnlineSttEndpointRuleSettings ResolveRule(const std::optional<bool>& mustContain,
                                                 const std::optional<double>& trailingMs,
                                                 const std::optional<double>& utteranceMs,
                                                 const OnlineSttEndpointRuleDefaults& d,
                                                 bool trailingZeroIsUnset,
                                                 bool utteranceZeroIsUnset) {
  OnlineSttEndpointRuleSettings r;
  r.mustContainNonSilence = mustContain.value_or(d.mustContainNonSilence);
  r.minTrailingSilenceSeconds = SecondsOr(trailingMs, d.minTrailingSilenceSeconds, trailingZeroIsUnset);
  r.minUtteranceLengthSeconds = SecondsOr(utteranceMs, d.minUtteranceLengthSeconds, utteranceZeroIsUnset);
  return r;
}

}  // namespace online_stt_init_detail

inline OnlineSttInitSettings ResolveOnlineSttInit(const OnlineSttInitRequest& q) {
  using namespace online_stt_init_detail;
  using D = OnlineSttInitDefaults;
  OnlineSttInitSettings s;
  s.modelType = TextOr(q.modelType, D::kModelType);
  s.enableEndpoint = q.enableEndpoint.value_or(D::kEnableEndpoint);
  s.decodingMethod = TextOr(q.decodingMethod, D::kDecodingMethod);
  const auto paths = Usable(q.maxActivePaths, 1.0);
  s.maxActivePaths = paths.has_value() && *paths <= 2147483647.0 ? static_cast<int32_t>(std::llround(*paths))
                                                                 : D::kMaxActivePaths;
  const auto score = q.hotwordsScore;
  s.hotwordsScore = score.has_value() && std::isfinite(*score) ? static_cast<float>(*score) : D::kHotwordsScore;
  const auto threads = Usable(q.numThreads, 1.0);
  s.numThreads = threads.has_value() && *threads <= 2147483647.0 ? static_cast<int32_t>(std::llround(*threads))
                                                                 : D::kNumThreads;
  s.provider = TextOr(q.provider, D::kProvider);
  const auto dither = Usable(q.dither, 0.0);
  s.dither = dither.has_value() ? static_cast<float>(*dither) : D::kDither;
  const auto blank = q.blankPenalty;
  s.blankPenalty = blank.has_value() && std::isfinite(*blank) ? static_cast<float>(*blank) : D::kBlankPenalty;
  s.debug = q.debug.value_or(D::kDebug);
  s.rule1 = ResolveRule(q.rule1MustContainNonSilence, q.rule1MinTrailingSilenceMs, q.rule1MinUtteranceLengthMs,
                        D::kRule1, /*trailingZeroIsUnset=*/true, /*utteranceZeroIsUnset=*/false);
  s.rule2 = ResolveRule(q.rule2MustContainNonSilence, q.rule2MinTrailingSilenceMs, q.rule2MinUtteranceLengthMs,
                        D::kRule2, /*trailingZeroIsUnset=*/true, /*utteranceZeroIsUnset=*/false);
  s.rule3 = ResolveRule(q.rule3MustContainNonSilence, q.rule3MinTrailingSilenceMs, q.rule3MinUtteranceLengthMs,
                        D::kRule3, /*trailingZeroIsUnset=*/false, /*utteranceZeroIsUnset=*/true);
  s.hotwordsFile = q.hotwordsFile;
  s.ruleFsts = q.ruleFsts;
  s.ruleFars = q.ruleFars;
  s.modelingUnit = q.modelingUnit;
  s.bpeVocab = q.bpeVocab;
  return s;
}

/**
 * Builds the request from an OptionMap (the Android bridge: only the keys the caller set are in
 * the map). Keys are the TS option names; false with `error` set on a wrongly typed value.
 */
inline bool ParseOnlineSttInitRequest(const OptionMap& map, OnlineSttInitRequest* out, std::string* error) {
  OptionReader r(map);
  OnlineSttInitRequest q;
  q.modelType = r.str("modelType");
  q.enableEndpoint = r.boolean("enableEndpoint");
  q.decodingMethod = r.str("decodingMethod");
  q.maxActivePaths = r.num("maxActivePaths");
  q.hotwordsScore = r.num("hotwordsScore");
  q.numThreads = r.num("numThreads");
  q.provider = r.str("provider");
  q.dither = r.num("dither");
  q.blankPenalty = r.num("blankPenalty");
  q.debug = r.boolean("debug");
  q.rule1MustContainNonSilence = r.boolean("rule1MustContainNonSilence");
  q.rule1MinTrailingSilenceMs = r.num("rule1MinTrailingSilenceMs");
  q.rule1MinUtteranceLengthMs = r.num("rule1MinUtteranceLengthMs");
  q.rule2MustContainNonSilence = r.boolean("rule2MustContainNonSilence");
  q.rule2MinTrailingSilenceMs = r.num("rule2MinTrailingSilenceMs");
  q.rule2MinUtteranceLengthMs = r.num("rule2MinUtteranceLengthMs");
  q.rule3MustContainNonSilence = r.boolean("rule3MustContainNonSilence");
  q.rule3MinTrailingSilenceMs = r.num("rule3MinTrailingSilenceMs");
  q.rule3MinUtteranceLengthMs = r.num("rule3MinUtteranceLengthMs");
  q.hotwordsFile = r.str("hotwordsFile").value_or("");
  q.ruleFsts = r.str("ruleFsts").value_or("");
  q.ruleFars = r.str("ruleFars").value_or("");
  q.modelingUnit = r.str("modelingUnit").value_or("");
  q.bpeVocab = r.str("bpeVocab").value_or("");
  if (!r.ok()) {
    if (error) *error = r.error();
    return false;
  }
  *out = std::move(q);
  return true;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ONLINE_STT_INIT_DEFAULTS_H
