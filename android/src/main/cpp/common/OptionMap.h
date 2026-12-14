/**
 * OptionMap.h
 *
 * A typed key/value map that crosses the bridge boundary unchanged: Android hands the JNI a
 * HashMap<String, Any> (String / Double / Boolean), iOS converts an NSDictionary. Numbers stay
 * binary doubles, so a value like 123456789 is never printed and parsed again. Header-only.
 *
 * A key that is absent (or null on the bridge) means "unset" (the shared C++ applies its default).
 * A key that is present with the wrong type is an error that names the key. A value of any other
 * type (an array, a map, ...) crosses as an "unsupported" entry that the parsers reject with one
 * message (RejectUnsupportedOptions), so both platforms fail alike. Keys a parser does not know
 * are ignored.
 *
 * Integer options accept whole numbers only (no rounding): 1.5 is an error, not 2.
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

/** False with `error` set when any entry is unsupported; the one message of both platforms. */
inline bool RejectUnsupportedOptions(const OptionMap& map, std::string* error) {
  for (const auto& entry : map) {
    if (entry.second.kind == OptionValue::Kind::kUnsupported) {
      if (error) *error = "option '" + entry.first + "' has an unsupported value type";
      return false;
    }
  }
  return true;
}

/**
 * Typed reads over an OptionMap. The first type mismatch is kept in error(); later reads still
 * return std::nullopt for that key, so a caller reads every key and checks ok() once.
 */
class OptionReader {
 public:
  explicit OptionReader(const OptionMap& map) : map_(map) {}

  std::optional<std::string> str(const std::string& key) {
    const OptionValue* v = find(key, OptionValue::Kind::kString, "a string");
    if (!v) return std::nullopt;
    return v->s;
  }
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
  /** A whole number inside the int32 range; 1.5 is an error (no rounding). */
  std::optional<int32_t> int32(const std::string& key) {
    const std::optional<double> d = num(key);
    if (!d.has_value()) return std::nullopt;
    if (!IsWholeInt32(*d)) {
      fail("option '" + key + "' must be a whole number in the 32-bit range");
      return std::nullopt;
    }
    return static_cast<int32_t>(*d);
  }
  /** A finite number inside the float range. */
  std::optional<float> float32(const std::string& key) {
    const std::optional<double> d = num(key);
    if (!d.has_value()) return std::nullopt;
    if (!FitsFloat(*d)) {
      fail("option '" + key + "' must be a finite number inside the float range");
      return std::nullopt;
    }
    return static_cast<float>(*d);
  }

  bool ok() const { return error_.empty(); }
  const std::string& error() const { return error_; }

 private:
  const OptionValue* find(const std::string& key, OptionValue::Kind kind, const char* what) {
    const auto it = map_.find(key);
    if (it == map_.end()) return nullptr;
    if (it->second.kind == OptionValue::Kind::kUnsupported) {
      fail("option '" + key + "' has an unsupported value type");
      return nullptr;
    }
    if (it->second.kind != kind) {
      fail("option '" + key + "' must be " + what);
      return nullptr;
    }
    return &it->second;
  }
  void fail(std::string message) {
    if (error_.empty()) error_ = std::move(message);
  }

  const OptionMap& map_;
  std::string error_;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_OPTION_MAP_H
