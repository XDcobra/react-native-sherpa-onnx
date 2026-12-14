/**
 * sherpa-onnx-kws-init-defaults.h
 *
 * The single source of the keyword-spotting defaults: the init scalars and the pipeline chunk
 * size. The bridges (Kotlin, ObjC++) pass only what the caller set (a KwsInitRequest: absent =
 * unset) and the wrapper calls ResolveKwsInit once, so Android and iOS hold no literal and cannot
 * drift. The TS docs (kws/types.ts) state the same values; a jest guard compares them with this
 * file. Header-only.
 *
 * Unset rules: a value the caller did not set takes its default; so does a numThreads below 1 and
 * an empty or blank provider. A number that is not finite is rejected (the one rule of
 * OptionMap.h), and so is a whole-number option (numTrailingBlanks, maxActivePaths, numThreads)
 * that is not a whole number inside the 32-bit range.
 * keywordsScore and keywordsThreshold are passed through as given (a negative score is valid).
 */

#ifndef SHERPA_ONNX_KWS_INIT_DEFAULTS_H
#define SHERPA_ONNX_KWS_INIT_DEFAULTS_H

#include "OptionMap.h"
#include "init/SoInitScalars.h"
#include "StreamingChunkSize.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace sherpaonnx {

struct KwsInitDefaults {
  static constexpr float kKeywordsScore = 1.5f;
  static constexpr float kKeywordsThreshold = 0.25f;
  static constexpr int32_t kNumTrailingBlanks = 2;
  static constexpr int32_t kMaxActivePaths = 4;
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
};

/** Samples per drain: 100 ms at 16 kHz, for a low wake latency. */
constexpr int32_t kKwsChunkSizeDefault = 1600;

/** The chunk size a pipeline start uses (see StreamingChunkSize.h); false when rejected. */
inline bool ResolveKwsChunkSize(double requested, int32_t sampleRate, int32_t* out) {
  return ResolveStreamingChunkSize(requested, kKwsChunkSizeDefault, sampleRate, out);
}

/** What the caller set: a nullopt field is unset. */
struct KwsInitRequest {
  std::optional<double> keywordsScore;
  std::optional<double> keywordsThreshold;
  std::optional<double> numTrailingBlanks;
  std::optional<double> maxActivePaths;
  std::optional<double> numThreads;
  std::optional<std::string> provider;
  std::optional<bool> debug;
};

/** The request with every default applied. */
struct KwsInitSettings {
  float keywordsScore = 0.f;
  float keywordsThreshold = 0.f;
  int32_t numTrailingBlanks = 0;
  int32_t maxActivePaths = 0;
  int32_t numThreads = 0;
  std::string provider;
  bool debug = false;
};

namespace kws_init_detail {

// The scalar rules are shared by every engine init (common/init/SoInitScalars.h).
using so_init::FloatOr;
using so_init::Trimmed;
using so_init::WholeOr;

}  // namespace kws_init_detail

/** True with `*out` filled; false with `*error` set (a non-whole or out-of-range value). */
inline bool ResolveKwsInit(const KwsInitRequest& q, KwsInitSettings* out, std::string* error) {
  using namespace kws_init_detail;
  using D = KwsInitDefaults;
  KwsInitSettings s;
  std::string err;
  if (!FloatOr("keywordsScore", q.keywordsScore, D::kKeywordsScore, &s.keywordsScore, &err) ||
      !FloatOr("keywordsThreshold", q.keywordsThreshold, D::kKeywordsThreshold, &s.keywordsThreshold,
               &err) ||
      !WholeOr("numTrailingBlanks", q.numTrailingBlanks, 0, D::kNumTrailingBlanks, &s.numTrailingBlanks,
             &err) ||
      !WholeOr("maxActivePaths", q.maxActivePaths, 1, D::kMaxActivePaths, &s.maxActivePaths, &err) ||
      !WholeOr("numThreads", q.numThreads, 1, D::kNumThreads, &s.numThreads, &err)) {
    if (error) *error = err;
    return false;
  }
  const std::string provider = q.provider.has_value() ? Trimmed(*q.provider) : "";
  s.provider = provider.empty() ? std::string(D::kProvider) : provider;
  s.debug = q.debug.value_or(D::kDebug);
  *out = std::move(s);
  return true;
}

/**
 * Builds the request from an OptionMap (the Android bridge: only the keys the caller set are in
 * the map; keys it does not know, such as the model paths, are ignored). False with `error` set
 * on an unsupported or wrongly typed value of a known key.
 */
inline bool ParseKwsInitRequest(const OptionMap& map, KwsInitRequest* out, std::string* error) {
  OptionReader r(map);
  KwsInitRequest q;
  q.keywordsScore = r.num("keywordsScore");
  q.keywordsThreshold = r.num("keywordsThreshold");
  q.numTrailingBlanks = r.num("numTrailingBlanks");
  q.maxActivePaths = r.num("maxActivePaths");
  q.numThreads = r.num("numThreads");
  q.provider = r.str("provider");
  q.debug = r.boolean("debug");
  if (!r.ok()) {
    if (error) *error = r.error();
    return false;
  }
  *out = std::move(q);
  return true;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_KWS_INIT_DEFAULTS_H
