/**
 * sherpa-onnx-online-stt-init-defaults.h
 *
 * The single source of the streaming (online) STT init defaults. The bridges (Kotlin, ObjC++)
 * pass only what the caller set (an OnlineSttInitRequest: absent = unset) and the wrapper calls
 * ResolveOnlineSttInit once, so Android and iOS cannot drift. The TS docs (streamingTypes.ts)
 * state the same values; a jest guard compares them with this file. Header-only.
 *
 * Unset rules (a modelingUnit or bpeVocab is trimmed here, once, for both platforms):
 * - a field the caller did not set takes its default;
 * - a number that is not finite takes its default, and so does a negative number where a
 *   negative value has no meaning (every rule time, maxActivePaths, numThreads, dither);
 * - rule1/rule2 min trailing silence and rule3 min utterance length of 0 also take the default,
 *   because sherpa-onnx has no "off" for them (a 0 s rule would end a segment on any silence);
 * - an empty or blank string takes its default.
 * Rule times cross the bridge in milliseconds and are converted once here.
 *
 * Errors (ResolveOnlineSttInit returns false with a message naming the option):
 * - maxActivePaths and numThreads accept whole numbers only: 1.5 is rejected (no rounding), and
 *   so is a whole number outside the 32-bit range;
 * - a number a float cannot hold (beyond FLT_MAX) is rejected as out of range.
 * hotwordsScore and blankPenalty are passed through as given, negative values included (the
 * online recognizer accepts them).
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
#include <utility>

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

/** The chunk size a pipeline start uses (see StreamingChunkSize.h); false when rejected. */
inline bool ResolveOnlineSttChunkSize(double requested, int32_t sampleRate, int32_t* out) {
  return ResolveStreamingChunkSize(requested, kOnlineSttChunkSizeDefault, sampleRate, out);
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

inline std::string OutOfRange(const char* key) { return std::string("option '") + key + "' is out of range"; }

/** A whole-number option: unset, not finite or below `minimum` gives `fallback`; a non-whole one is an error. */
inline bool WholeOr(const char* key, const std::optional<double>& v, int32_t minimum, int32_t fallback,
                    int32_t* out, std::string* error) {
  if (!v.has_value() || !std::isfinite(*v)) {
    *out = fallback;
    return true;
  }
  if (!IsWholeInt32(*v)) {
    *error = std::string("option '") + key + "' must be a whole number in the 32-bit range";
    return false;
  }
  *out = *v < static_cast<double>(minimum) ? fallback : static_cast<int32_t>(*v);
  return true;
}

/** A float option that keeps negative values: unset or not finite gives `fallback`. */
inline bool FloatOr(const char* key, const std::optional<double>& v, float fallback, float* out,
                    std::string* error) {
  if (!v.has_value() || !std::isfinite(*v)) {
    *out = fallback;
    return true;
  }
  if (!FitsFloat(*v)) {
    *error = OutOfRange(key);
    return false;
  }
  *out = static_cast<float>(*v);
  return true;
}

/** A float option that needs >= 0: unset, not finite or negative gives `fallback`. */
inline bool NonNegativeFloatOr(const char* key, const std::optional<double>& v, float fallback,
                               float* out, std::string* error) {
  return FloatOr(key, Usable(v, 0.0), fallback, out, error);
}

/** Rule time in ms -> seconds; unset, negative, not finite (and 0 when `zeroIsUnset`) gives `fallback`. */
inline bool SecondsOr(const char* key, const std::optional<double>& ms, float fallback, bool zeroIsUnset,
                      float* out, std::string* error) {
  const std::optional<double> u = Usable(ms, 0.0);
  if (!u.has_value() || (zeroIsUnset && *u <= 0.0)) {
    *out = fallback;
    return true;
  }
  const double seconds = *u / 1000.0;
  if (!FitsFloat(seconds)) {
    *error = OutOfRange(key);
    return false;
  }
  *out = static_cast<float>(seconds);
  return true;
}

inline bool ResolveRule(const char* trailingKey, const char* utteranceKey,
                        const std::optional<bool>& mustContain, const std::optional<double>& trailingMs,
                        const std::optional<double>& utteranceMs, const OnlineSttEndpointRuleDefaults& d,
                        bool trailingZeroIsUnset, bool utteranceZeroIsUnset,
                        OnlineSttEndpointRuleSettings* out, std::string* error) {
  out->mustContainNonSilence = mustContain.value_or(d.mustContainNonSilence);
  return SecondsOr(trailingKey, trailingMs, d.minTrailingSilenceSeconds, trailingZeroIsUnset,
                   &out->minTrailingSilenceSeconds, error) &&
         SecondsOr(utteranceKey, utteranceMs, d.minUtteranceLengthSeconds, utteranceZeroIsUnset,
                   &out->minUtteranceLengthSeconds, error);
}

}  // namespace online_stt_init_detail

/**
 * Applies the defaults. True with `*out` filled; false with `*error` set when a whole-number
 * option is not whole (or outside the 32-bit range) or a number is beyond the float range.
 */
inline bool ResolveOnlineSttInit(const OnlineSttInitRequest& q, OnlineSttInitSettings* out,
                                 std::string* error) {
  using namespace online_stt_init_detail;
  using D = OnlineSttInitDefaults;
  OnlineSttInitSettings s;
  std::string err;
  s.modelType = TextOr(q.modelType, D::kModelType);
  s.enableEndpoint = q.enableEndpoint.value_or(D::kEnableEndpoint);
  s.decodingMethod = TextOr(q.decodingMethod, D::kDecodingMethod);
  s.provider = TextOr(q.provider, D::kProvider);
  s.debug = q.debug.value_or(D::kDebug);
  const bool ok =
      WholeOr("maxActivePaths", q.maxActivePaths, 1, D::kMaxActivePaths, &s.maxActivePaths, &err) &&
      FloatOr("hotwordsScore", q.hotwordsScore, D::kHotwordsScore, &s.hotwordsScore, &err) &&
      WholeOr("numThreads", q.numThreads, 1, D::kNumThreads, &s.numThreads, &err) &&
      NonNegativeFloatOr("dither", q.dither, D::kDither, &s.dither, &err) &&
      FloatOr("blankPenalty", q.blankPenalty, D::kBlankPenalty, &s.blankPenalty, &err) &&
      ResolveRule("rule1MinTrailingSilenceMs", "rule1MinUtteranceLengthMs", q.rule1MustContainNonSilence,
                  q.rule1MinTrailingSilenceMs, q.rule1MinUtteranceLengthMs, D::kRule1,
                  /*trailingZeroIsUnset=*/true, /*utteranceZeroIsUnset=*/false, &s.rule1, &err) &&
      ResolveRule("rule2MinTrailingSilenceMs", "rule2MinUtteranceLengthMs", q.rule2MustContainNonSilence,
                  q.rule2MinTrailingSilenceMs, q.rule2MinUtteranceLengthMs, D::kRule2,
                  /*trailingZeroIsUnset=*/true, /*utteranceZeroIsUnset=*/false, &s.rule2, &err) &&
      ResolveRule("rule3MinTrailingSilenceMs", "rule3MinUtteranceLengthMs", q.rule3MustContainNonSilence,
                  q.rule3MinTrailingSilenceMs, q.rule3MinUtteranceLengthMs, D::kRule3,
                  /*trailingZeroIsUnset=*/false, /*utteranceZeroIsUnset=*/true, &s.rule3, &err);
  if (!ok) {
    if (error) *error = err;
    return false;
  }
  s.hotwordsFile = q.hotwordsFile;
  s.ruleFsts = q.ruleFsts;
  s.ruleFars = q.ruleFars;
  s.modelingUnit = Trimmed(q.modelingUnit);
  s.bpeVocab = Trimmed(q.bpeVocab);
  *out = std::move(s);
  return true;
}

/**
 * Builds the request from an OptionMap (the Android bridge: only the keys the caller set are in
 * the map). Keys are the TS option names; a key it does not know (the init mode, the model
 * directory, ...) is ignored. False with `error` set on an unsupported or wrongly typed value.
 */
inline bool ParseOnlineSttInitRequest(const OptionMap& map, OnlineSttInitRequest* out, std::string* error) {
  if (!RejectUnsupportedOptions(map, error)) return false;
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
