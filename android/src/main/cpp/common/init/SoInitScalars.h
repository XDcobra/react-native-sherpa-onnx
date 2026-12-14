/**
 * SoInitScalars.h
 *
 * The scalar rules every engine init shares, written once: trimming, the unset rule ("a value the
 * caller did not set, or that is not usable, takes the default"), the whole-number rule and the
 * float range rule. The per-feature Resolve*Init functions (online STT, KWS, VAD, ...) and the
 * option table (SoInitOptionTable.h) call these, so the bridges (Kotlin, ObjC++) hold no clamp.
 * Header-only.
 *
 * - A number that is unset or not finite gives the default.
 * - A whole-number option below its minimum gives the default; one that is not whole (1.5) or
 *   outside the 32-bit range is an error naming the key (no rounding, no truncation).
 * - A float option beyond FLT_MAX is an error naming the key.
 * - A string is trimmed; a blank one is unset.
 */

#ifndef SHERPA_ONNX_SO_INIT_SCALARS_H
#define SHERPA_ONNX_SO_INIT_SCALARS_H

#include "OptionMap.h"

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace sherpaonnx {
namespace so_init {

inline std::string Trimmed(const std::string& v) {
  const char* ws = " \t\r\n";
  const size_t b = v.find_first_not_of(ws);
  if (b == std::string::npos) return "";
  return v.substr(b, v.find_last_not_of(ws) - b + 1);
}

/** The trimmed string, or nullopt when unset or blank. */
inline std::optional<std::string> TrimmedOrUnset(const std::optional<std::string>& v) {
  if (!v.has_value()) return std::nullopt;
  std::string t = Trimmed(*v);
  if (t.empty()) return std::nullopt;
  return t;
}

/** The trimmed string, or `fallback` when unset or blank. */
inline std::string TextOr(const std::optional<std::string>& v, const char* fallback) {
  const std::optional<std::string> t = TrimmedOrUnset(v);
  return t.has_value() ? *t : std::string(fallback);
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

/** A float option clamped up to 0: unset or not finite gives `fallback`, a negative one 0. */
inline bool ClampedNonNegativeFloatOr(const char* key, const std::optional<double>& v, float fallback,
                                      float* out, std::string* error) {
  if (!v.has_value() || !std::isfinite(*v)) {
    *out = fallback;
    return true;
  }
  return FloatOr(key, std::optional<double>(*v < 0.0 ? 0.0 : *v), fallback, out, error);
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

/**
 * Seconds -> whole milliseconds (rounded to nearest, once): unset, negative or not finite gives
 * `fallbackMs`; a value that does not fit 32 bits is an error.
 */
inline bool SecondsToMsOr(const char* key, const std::optional<double>& seconds, int32_t fallbackMs,
                          int32_t* out, std::string* error) {
  const std::optional<double> u = Usable(seconds, 0.0);
  if (!u.has_value()) {
    *out = fallbackMs;
    return true;
  }
  const double ms = std::round(*u * 1000.0);
  if (!IsWholeInt32(ms)) {
    *error = OutOfRange(key);
    return false;
  }
  *out = static_cast<int32_t>(ms);
  return true;
}

}  // namespace so_init
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_INIT_SCALARS_H
