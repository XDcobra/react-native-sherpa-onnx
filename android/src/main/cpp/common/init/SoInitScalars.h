/**
 * SoInitScalars.h
 *
 * The string and scalar helpers every engine init reads its options with: the rows of the option
 * table (SoInitOptionTable.h) and the string options of the STT init and the TTS generation
 * options. They apply the one rule layer of OptionMap.h (option_rule): one message per condition,
 * one non-finite rule. Header-only.
 *
 * - An unset number gives the default; a number the caller set that is not finite is an error.
 * - A whole-number option below its minimum gives the default; one that is not whole (1.5) or
 *   outside the 32-bit range is an error naming the key (no rounding, no truncation).
 * - A float option beyond FLT_MAX is an error naming the key.
 * - A string is trimmed; a blank one is unset.
 */

#ifndef SHERPA_ONNX_SO_INIT_SCALARS_H
#define SHERPA_ONNX_SO_INIT_SCALARS_H

#include "OptionMap.h"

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

/** A whole-number option: unset or below `minimum` gives `fallback`; not finite or not whole is an error. */
inline bool WholeOr(const char* key, const std::optional<double>& v, int32_t minimum, int32_t fallback,
                    int32_t* out, std::string* error) {
  if (!v.has_value()) {
    *out = fallback;
    return true;
  }
  if (!option_rule::CheckNumber(key, *v, /*whole=*/true, /*nonNegative=*/false, error)) return false;
  *out = *v < static_cast<double>(minimum) ? fallback : static_cast<int32_t>(*v);
  return true;
}

/** A float option that keeps negative values: unset gives `fallback`; not finite is an error. */
inline bool FloatOr(const char* key, const std::optional<double>& v, float fallback, float* out,
                    std::string* error) {
  if (!v.has_value()) {
    *out = fallback;
    return true;
  }
  if (!option_rule::CheckNumber(key, *v, /*whole=*/false, /*nonNegative=*/false, error)) return false;
  *out = static_cast<float>(*v);
  return true;
}

/** A float option that needs >= 0: unset or negative gives `fallback`; not finite is an error. */
inline bool NonNegativeFloatOr(const char* key, const std::optional<double>& v, float fallback,
                               float* out, std::string* error) {
  if (v.has_value() && std::isfinite(*v) && *v < 0.0) {
    *out = fallback;
    return true;
  }
  return FloatOr(key, v, fallback, out, error);
}

/**
 * Rule time in ms -> seconds: unset, negative (and 0 when `zeroIsUnset`) gives `fallback`; not finite
 * is an error. With `negativeIsInvalid` a negative value is an error too (the engine has no meaning
 * for it: it is never silently replaced by the default).
 */
inline bool SecondsOr(const char* key, const std::optional<double>& ms, float fallback, bool zeroIsUnset,
                      float* out, std::string* error, bool negativeIsInvalid = false) {
  if (ms.has_value() && !option_rule::CheckNumber(key, *ms, /*whole=*/false, /*nonNegative=*/negativeIsInvalid, error)) {
    return false;
  }
  if (!ms.has_value() || *ms < 0.0 || (zeroIsUnset && *ms == 0.0)) {
    *out = fallback;
    return true;
  }
  const double seconds = *ms / 1000.0;
  if (!FitsFloat(seconds)) {
    *error = option_rule::OutOfRange(key);
    return false;
  }
  *out = static_cast<float>(seconds);
  return true;
}

}  // namespace so_init
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SO_INIT_SCALARS_H
