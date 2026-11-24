#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

/**
 * A small JSON reader for the text descriptions that cross the bridge as one
 * string (E26). Objects, arrays, strings (with \uXXXX escapes and surrogate
 * pairs), numbers, true / false / null. No comments, no trailing commas.
 */
struct JsonValue {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool boolean = false;
  double number = 0;
  std::string string;
  std::vector<JsonValue> array;
  /** Object members in source order. */
  std::vector<std::pair<std::string, JsonValue>> members;

  bool isObject() const { return type == Type::Object; }
  bool isArray() const { return type == Type::Array; }
  bool isString() const { return type == Type::String; }
  bool isNumber() const { return type == Type::Number; }
  bool isBool() const { return type == Type::Bool; }
  bool isNull() const { return type == Type::Null; }
  /** The member `key` of an object, or null. */
  const JsonValue* find(const std::string& key) const;
};

/** Parses `json`; fails with `VIDEO_INVALID_ARGUMENT` and the byte offset of the error. */
Result<JsonValue> ParseJson(const std::string& json);

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
