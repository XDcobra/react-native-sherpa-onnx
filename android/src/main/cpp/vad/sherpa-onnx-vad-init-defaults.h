/**
 * sherpa-onnx-vad-init-defaults.h
 *
 * The single source of the VAD init defaults and scalar rules. The bridges (Kotlin, ObjC++) pass
 * only what the caller set (an OptionMap: absent = unset) and ResolveVadInit
 * (sherpa-onnx-vad-init.h) applies this file once, so Android and iOS hold no literal and cannot
 * drift. The TS docs (vad/types.ts, docs/vad-streaming.md) state the same values; a jest guard
 * compares them with this file. Header-only; the scalars are rows of the shared option table
 * (common/init/SoInitOptionTable.h).
 *
 * Unset rules: a value the caller did not set, or that is not finite, takes its default; so does
 * a sampleRate, numThreads or windowSize below 1, a negative duration and a blank provider. A
 * whole-number option (sampleRate, numThreads, windowSize, the two durations in ms) that is not a
 * whole number inside the 32-bit range is an error naming the key. A negative threshold is 0.
 * maxSpeechDurationS crosses in seconds and becomes whole milliseconds once, rounded to nearest.
 * speechDurationMs is the older name of minSpeechDurationMs; minSpeechDurationMs wins when both
 * are set. The window of an unset windowSize depends on the model type.
 */

#ifndef SHERPA_ONNX_VAD_INIT_DEFAULTS_H
#define SHERPA_ONNX_VAD_INIT_DEFAULTS_H

#include "OptionMap.h"
#include "init/SoInitOptionTable.h"

#include <cstdint>
#include <optional>
#include <string>

namespace sherpaonnx {

struct VadInitDefaults {
  static constexpr int32_t kSampleRate = 16000;
  static constexpr int32_t kNumThreads = 1;
  static constexpr const char* kProvider = "cpu";
  static constexpr bool kDebug = false;
  static constexpr float kThreshold = 0.5f;
  static constexpr int32_t kMinSpeechDurationMs = 250;
  static constexpr int32_t kMinSilenceDurationMs = 250;
  static constexpr int32_t kMaxSpeechDurationMs = 5000;
  static constexpr int32_t kWindowSizeSilero = 512;
  static constexpr int32_t kWindowSizeTen = 256;
  /** Seconds of audio the detector buffers (not a public option). */
  static constexpr float kBufferSizeSeconds = 30.f;
};

/** What the caller set: a nullopt field is unset. */
struct VadInitRequest {
  std::optional<double> sampleRate;
  std::optional<double> numThreads;
  std::optional<std::string> provider;
  std::optional<bool> debug;
  std::optional<double> threshold;
  std::optional<double> minSpeechDurationMs;
  /** The older name of minSpeechDurationMs. */
  std::optional<double> speechDurationMs;
  std::optional<double> silenceDurationMs;
  std::optional<double> windowSize;
  std::optional<double> maxSpeechDurationS;
};

/** The request with every default applied (windowSize still 0 = the default of the model type). */
struct VadInitSettings {
  int32_t sampleRate = 0;
  int32_t numThreads = 0;
  std::string provider;
  bool debug = false;
  float scoreThreshold = 0.f;
  int32_t minSpeechDurationMs = 0;
  int32_t minSilenceDurationMs = 0;
  int32_t windowSize = 0;
  int32_t maxSpeechDurationMs = 0;
};

/** The scalar rows: a new VAD option is one row here and one field in each struct above. */
inline const InitOptRow<VadInitRequest, VadInitSettings> (&VadInitRows())[9] {
  using D = VadInitDefaults;
  using Q = VadInitRequest;
  using S = VadInitSettings;
  static const InitOptRow<Q, S> rows[9] = {
      WholeRow<Q, S>("sampleRate", &Q::sampleRate, &S::sampleRate, 1, D::kSampleRate),
      WholeRow<Q, S>("numThreads", &Q::numThreads, &S::numThreads, 1, D::kNumThreads),
      TextRow<Q, S>("provider", &Q::provider, &S::provider, D::kProvider),
      BoolRow<Q, S>("debug", &Q::debug, &S::debug, D::kDebug),
      FloatRow<Q, S>(InitOptKind::kClampedNonNegFloat, "threshold", &Q::threshold, &S::scoreThreshold,
                     D::kThreshold),
      WholeRow<Q, S>("minSpeechDurationMs", &Q::minSpeechDurationMs, &S::minSpeechDurationMs, 0,
                     D::kMinSpeechDurationMs),
      WholeRow<Q, S>("silenceDurationMs", &Q::silenceDurationMs, &S::minSilenceDurationMs, 0,
                     D::kMinSilenceDurationMs),
      // 0 = unset here; ResolveVadInitSettings fills the window of the model type.
      WholeRow<Q, S>("windowSize", &Q::windowSize, &S::windowSize, 1, 0),
      SecondsToMsRow<Q, S>("maxSpeechDurationS", &Q::maxSpeechDurationS, &S::maxSpeechDurationMs,
                           D::kMaxSpeechDurationMs),
  };
  return rows;
}

/** Window of an unset windowSize: silero 512, ten 256. */
inline int32_t VadDefaultWindowSize(bool tenVad) {
  return tenVad ? VadInitDefaults::kWindowSizeTen : VadInitDefaults::kWindowSizeSilero;
}

/**
 * Builds the request from an OptionMap (only the keys the caller set are in it; keys it does not
 * know, such as the init mode and the model directory, are ignored). False with `error` set on an
 * unsupported or wrongly typed value of a known key.
 */
inline bool ParseVadInitRequest(const OptionMap& map, VadInitRequest* out, std::string* error) {
  OptionReader r(map);
  VadInitRequest q;
  ParseInitRows(VadInitRows(), r, &q);
  q.speechDurationMs = r.num("speechDurationMs");
  if (!r.ok()) {
    if (error) *error = r.error();
    return false;
  }
  *out = std::move(q);
  return true;
}

/**
 * Applies the defaults and range rules. `tenVad` selects the default window. True with `*out`
 * filled; false with `*error` set on a non-whole whole-number option or a value out of range.
 */
inline bool ResolveVadInitSettings(const VadInitRequest& request, bool tenVad, VadInitSettings* out,
                                   std::string* error) {
  VadInitRequest q = request;
  if (!q.minSpeechDurationMs.has_value()) q.minSpeechDurationMs = q.speechDurationMs;
  VadInitSettings s;
  std::string err;
  if (!ResolveInitRows(VadInitRows(), q, &s, &err)) {
    if (error) *error = err;
    return false;
  }
  if (s.windowSize == 0) s.windowSize = VadDefaultWindowSize(tenVad);
  *out = std::move(s);
  return true;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_VAD_INIT_DEFAULTS_H
