#pragma once

/**
 * so::Value: the neutral value the shared C++ builds a bridge result from, once for both
 * platforms. A result's JS-facing keys are decided in one place (a builder returning a Value);
 * each platform converts it with one generic converter (Android: jni/jni_so_value.h to
 * HashMap / ArrayList, iOS: ios/common/SoValueObjC.h to NSDictionary / NSArray) instead of
 * hand-written per-platform field lists.
 *
 * Kinds: Null, Bool, Int (64 bit), Double, String (UTF-8), packed Float32Array /
 * Int32Array / Int64Array (one node each), Array, Map (insertion ordered, keys
 * unique by the builder's contract). A Null map entry is not converted (the key is absent on the
 * platform side). ExplicitNull keeps a map key with a null value (NSNull on iOS, a present
 * Java null on Android). Always use JniWritables.soValueMap for converted maps so those keys
 * survive at every depth. Both null kinds preserve array positions.
 *
 * Cost: a node is one std::variant (32 bytes); a string is its own allocation only past the small
 * string buffer. Build only what the platform hands to JS: a bulk list nobody reads must not be
 * turned into nodes (see CountNodes, which result tests assert).
 */

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace so {

class Value {
 public:
  enum class Kind : uint8_t {
    Null, Bool, Int, Double, String, Array, Map, Float32Array, Int32Array, ExplicitNull, Int64Array
  };

  using Array = std::vector<Value>;
  using MapEntry = std::pair<std::string, Value>;
  using Map = std::vector<MapEntry>;

  Value() = default;

  // Unlike an optional Null, this keeps a required key whose JS value is null.
  static Value ExplicitNull() { return Value(Storage(std::in_place_index<9>)); }
  static Value Bool(bool v) { return Value(Storage(std::in_place_index<1>, v)); }
  static Value Int(int64_t v) { return Value(Storage(std::in_place_index<2>, v)); }
  static Value Double(double v) { return Value(Storage(std::in_place_index<3>, v)); }
  static Value String(std::string v) {
    return Value(Storage(std::in_place_index<4>, std::move(v)));
  }
  static Value MakeArray() { return Value(Storage(std::in_place_index<5>)); }
  static Value MakeMap() { return Value(Storage(std::in_place_index<6>)); }

  static Value Float32Array(std::vector<float> items) {
    return Value(Storage(std::in_place_index<7>, std::move(items)));
  }
  static Value Int32Array(std::vector<int32_t> items) {
    return Value(Storage(std::in_place_index<8>, std::move(items)));
  }

  // Microsecond timelines must survive a trip through a worker without rounding.
  static Value Int64Array(std::vector<int64_t> items) {
    return Value(Storage(std::in_place_index<10>, std::move(items)));
  }

  Kind kind() const { return static_cast<Kind>(storage_.index()); }
  bool IsNull() const { return kind() == Kind::Null; }

  bool AsBool() const { return std::get<1>(storage_); }
  int64_t AsInt() const { return std::get<2>(storage_); }
  double AsDouble() const { return std::get<3>(storage_); }
  const std::string& AsString() const { return std::get<4>(storage_); }
  const Array& AsArray() const { return std::get<5>(storage_); }
  const Map& AsMap() const { return std::get<6>(storage_); }

  const std::vector<float>& AsFloat32Array() const { return std::get<7>(storage_); }
  const std::vector<int32_t>& AsInt32Array() const { return std::get<8>(storage_); }

  const std::vector<int64_t>& AsInt64Array() const { return std::get<10>(storage_); }

  /** Appends to an Array value. */
  void Push(Value v) { std::get<5>(storage_).push_back(std::move(v)); }
  /** Appends to a Map value; no duplicate check (the builder owns its keys). */
  void Set(std::string key, Value v) {
    std::get<6>(storage_).emplace_back(std::move(key), std::move(v));
  }
  void Reserve(size_t n) {
    if (kind() == Kind::Array) std::get<5>(storage_).reserve(n);
    if (kind() == Kind::Map) std::get<6>(storage_).reserve(n);
  }

  /** The entry of a Map value, or nullptr (also for a non-map). */
  const Value* Find(const std::string& key) const {
    if (kind() != Kind::Map) return nullptr;
    for (const auto& entry : std::get<6>(storage_)) {
      if (entry.first == key) return &entry.second;
    }
    return nullptr;
  }

  /** Number of nodes in this tree (this node included). */
  size_t CountNodes() const {
    size_t n = 1;
    if (kind() == Kind::Array) {
      for (const auto& child : std::get<5>(storage_)) n += child.CountNodes();
    } else if (kind() == Kind::Map) {
      for (const auto& entry : std::get<6>(storage_)) n += entry.second.CountNodes();
    }
    return n;
  }

 private:
  using Storage =
      std::variant<std::monostate, bool, int64_t, double, std::string, Array, Map,
                   std::vector<float>, std::vector<int32_t>, std::nullptr_t, std::vector<int64_t>>;
  explicit Value(Storage storage) : storage_(std::move(storage)) {}
  Storage storage_;
};

}  // namespace so
