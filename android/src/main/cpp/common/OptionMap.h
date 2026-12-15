/**
 * OptionMap.h
 *
 * A typed key/value map that crosses the bridge boundary unchanged: Android hands the JNI a
 * HashMap<String, Any> (String / Double / Boolean), iOS converts an NSDictionary. Numbers stay
 * binary doubles, so a value like 123456789 is never printed and parsed again. Header-only.
 *
 * A key that is absent (or null on the bridge) means "unset" (the shared C++ applies its default).
 * A key that is present with the wrong type is an error that names the key. A value of any other
 * type (an array, a map, ...) crosses as an "unsupported" entry; OptionReader rejects it with one
 * message when a known key is read (so both platforms fail alike). Keys a parser does not know
 * are ignored, whatever their value.
 *
 * Integer options accept whole numbers only (no rounding): 1.5 is an error, not 2.
 *
 * The scalar rules and their messages are written once, here (option_rule): every typed read
 * (OptionReader) and every init scalar helper (init/SoInitScalars.h, init/SoInitOptionTable.h)
 * uses them, so one condition has one message. A number the caller set that is not finite (NaN,
 * an infinity) is an error naming the key, never a silent default.
 */

#ifndef SHERPA_ONNX_OPTION_MAP_H
#define SHERPA_ONNX_OPTION_MAP_H

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

struct OptionValue {
  enum class Kind { kString, kNumber, kBool, kUnsupported };
  Kind kind = Kind::kString;
  std::string s;
  double n = 0.0;
  bool b = false;

  static OptionValue String(std::string v) {
    OptionValue o;
    o.kind = Kind::kString;
    o.s = std::move(v);
    return o;
  }
  static OptionValue Number(double v) {
    OptionValue o;
    o.kind = Kind::kNumber;
    o.n = v;
    return o;
  }
  static OptionValue Bool(bool v) {
    OptionValue o;
    o.kind = Kind::kBool;
    o.b = v;
    return o;
  }
  /** A value the bridge could not type (an array, a map, ...); the parsers reject it. */
  static OptionValue Unsupported() {
    OptionValue o;
    o.kind = Kind::kUnsupported;
    return o;
  }
};

using OptionMap = std::map<std::string, OptionValue>;

/** A finite whole number inside the int32 range. */
inline bool IsWholeInt32(double d) {
  return std::isfinite(d) && d == std::trunc(d) &&
         d >= static_cast<double>(std::numeric_limits<int32_t>::min()) &&
         d <= static_cast<double>(std::numeric_limits<int32_t>::max());
}

/** A finite number a float can hold (a bigger one would turn into infinity). */
inline bool FitsFloat(double d) { return std::isfinite(d) && std::fabs(d) <= static_cast<double>(FLT_MAX); }

/** The one message of each scalar condition (the key is the public option name). */
namespace option_rule {

inline std::string Named(const std::string& key) { return "option '" + key + "'"; }
inline std::string WrongType(const std::string& key, const char* what) { return Named(key) + " must be " + what; }
inline std::string Unsupported(const std::string& key) { return Named(key) + " has an unsupported value type"; }
inline std::string NotFinite(const std::string& key) { return Named(key) + " must be a finite number"; }
inline std::string NotWholeInt32(const std::string& key) {
  return Named(key) + " must be a whole number in the 32-bit range";
}
inline std::string OutsideFloat(const std::string& key) { return Named(key) + " is outside the float range"; }
inline std::string Negative(const std::string& key) { return Named(key) + " must not be negative"; }
inline std::string OutOfRange(const std::string& key) { return Named(key) + " is out of range"; }
inline std::string NotPositive(const std::string& key) { return Named(key) + " must be a whole number >= 1"; }

/**
 * The number rules in one place: `*message` is set (and false returned) for a value that is not
 * finite, not whole when `whole`, outside int32 (whole) or float range, or negative when
 * `nonNegative`.
 */
inline bool CheckNumber(const std::string& key, double v, bool whole, bool nonNegative, std::string* message) {
  if (!std::isfinite(v)) {
    *message = NotFinite(key);
    return false;
  }
  if (whole ? !IsWholeInt32(v) : !FitsFloat(v)) {
    *message = whole ? NotWholeInt32(key) : OutsideFloat(key);
    return false;
  }
  if (nonNegative && v < 0.0) {
    *message = Negative(key);
    return false;
  }
  return true;
}

}  // namespace option_rule

/**
 * Typed reads over an OptionMap. The first failure is kept in error() (and its key in
 * errorKey()); later reads still return std::nullopt for that key, so a caller reads every key
 * and checks ok() once.
 */
class OptionReader {
 public:
  explicit OptionReader(const OptionMap& map) : map_(map) {}

  std::optional<std::string> str(const std::string& key) {
    const OptionValue* v = find(key, OptionValue::Kind::kString, "a string");
    if (!v) return std::nullopt;
    return v->s;
  }
  /** The raw number (type checked only; the init scalars apply option_rule themselves). */
  std::optional<double> num(const std::string& key) {
    const OptionValue* v = find(key, OptionValue::Kind::kNumber, "a number");
    if (!v) return std::nullopt;
    return v->n;
  }
  std::optional<bool> boolean(const std::string& key) {
    const OptionValue* v = find(key, OptionValue::Kind::kBool, "a boolean");
    if (!v) return std::nullopt;
    return v->b;
  }
  /** A finite whole number inside the int32 range (no rounding); `nonNegative` rejects < 0. */
  std::optional<int32_t> int32(const std::string& key, bool nonNegative = false) {
    const std::optional<double> d = checked(key, /*whole=*/true, nonNegative);
    if (!d.has_value()) return std::nullopt;
    return static_cast<int32_t>(*d);
  }
  /** A finite number inside the float range; `nonNegative` rejects < 0. */
  std::optional<float> float32(const std::string& key, bool nonNegative = false) {
    const std::optional<double> d = checked(key, /*whole=*/false, nonNegative);
    if (!d.has_value()) return std::nullopt;
    return static_cast<float>(*d);
  }

  bool ok() const { return error_.empty(); }
  const std::string& error() const { return error_; }
  /** The key of the first failure ("" while ok()). */
  const std::string& errorKey() const { return errorKey_; }

 private:
  std::optional<double> checked(const std::string& key, bool whole, bool nonNegative) {
    const std::optional<double> d = num(key);
    if (!d.has_value()) return std::nullopt;
    std::string message;
    if (!option_rule::CheckNumber(key, *d, whole, nonNegative, &message)) {
      fail(key, std::move(message));
      return std::nullopt;
    }
    return d;
  }
  const OptionValue* find(const std::string& key, OptionValue::Kind kind, const char* what) {
    const auto it = map_.find(key);
    if (it == map_.end()) return nullptr;
    if (it->second.kind == OptionValue::Kind::kUnsupported) {
      fail(key, option_rule::Unsupported(key));
      return nullptr;
    }
    if (it->second.kind != kind) {
      fail(key, option_rule::WrongType(key, what));
      return nullptr;
    }
    return &it->second;
  }
  void fail(const std::string& key, std::string message) {
    if (!error_.empty()) return;
    error_ = std::move(message);
    errorKey_ = key;
  }

  const OptionMap& map_;
  std::string error_;
  std::string errorKey_;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_OPTION_MAP_H
