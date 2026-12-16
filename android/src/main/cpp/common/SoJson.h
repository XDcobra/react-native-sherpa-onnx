#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace so {

/**
 * A small JSON reader for objects, arrays, strings (with \uXXXX escapes and surrogate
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
  const JsonValue* find(std::string_view key) const;
  std::string_view raw(std::string_view input) const { return input.substr(begin, end - begin); }
  bool readInt(int& out) const;
  bool readInt64(std::string_view input, int64_t& out) const;

  size_t begin = 0;
  size_t end = 0;
};

struct JsonParseResult {
  bool ok = false;
  std::string error;
  size_t offset = 0;
  JsonValue value;

  std::string message() const;
};

/** Parses a complete JSON document with a bounded nesting depth. */
JsonParseResult ParseJson(std::string_view json, int maxDepth = 64);

/** Incremental reads for large model files whose dictionaries are built directly. */
class JsonCursor {
 public:
  JsonCursor(std::string_view json, std::string_view name) : json_(json), name_(name) {}

  char Peek();
  bool AtEnd();
  bool Consume(char token);
  void Expect(char token);
  std::string ParseString();
  int64_t ParseInt();
  void SkipValue();
  [[noreturn]] void Fail(std::string_view error) const;

 private:
  std::string_view json_;
  std::string_view name_;
  size_t offset_ = 0;
};

}  // namespace so
