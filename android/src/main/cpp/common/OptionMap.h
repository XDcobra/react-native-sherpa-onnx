/**
 * OptionMap.h
 *
 * A typed key/value map that crosses the bridge boundary unchanged: Android hands the JNI a
 * HashMap<String, Any> (String / Double / Boolean), iOS converts an NSDictionary. Numbers stay
 * binary doubles, so a value like 123456789 is never printed and parsed again. Header-only.
 *
 * A key that is absent means "unset" (the shared C++ applies its default). A key that is present
 * with the wrong type is an error that names the key.
 */

#ifndef SHERPA_ONNX_OPTION_MAP_H
#define SHERPA_ONNX_OPTION_MAP_H

#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace sherpaonnx {

struct OptionValue {
  enum class Kind { kString, kNumber, kBool };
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
};

using OptionMap = std::map<std::string, OptionValue>;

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
  /** A whole number: a finite double inside the int32 range, rounded to the nearest integer. */
  std::optional<int32_t> int32(const std::string& key) {
    const std::optional<double> d = num(key);
    if (!d.has_value()) return std::nullopt;
    if (!std::isfinite(*d) || *d < static_cast<double>(std::numeric_limits<int32_t>::min()) ||
        *d > static_cast<double>(std::numeric_limits<int32_t>::max())) {
      fail("option '" + key + "' must be a whole number in the 32-bit range");
      return std::nullopt;
    }
    return static_cast<int32_t>(std::llround(*d));
  }

  bool ok() const { return error_.empty(); }
  const std::string& error() const { return error_; }

 private:
  const OptionValue* find(const std::string& key, OptionValue::Kind kind, const char* what) {
    const auto it = map_.find(key);
    if (it == map_.end()) return nullptr;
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
