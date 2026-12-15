#pragma once

/**
 * The expected platform structure of a so::Value, as one text, shared by the Android converter
 * test (a fake JNIEnv) and the iOS converter test (Foundation): both must produce a structure
 * whose snapshot equals ExpectedSnapshot(value), so the two platforms agree on the same value.
 *
 * Format: null | b:0/1 | i:<int> | d:<%.17g> | s:"<UTF-16 units>" | [a,b] | {key=v,...}
 * (map keys sorted; a Null map entry is absent; a Null array element is `null`; every string,
 * keys included, is UTF-16 after the lenient decoding the platforms share; units outside
 * printable ASCII are \uXXXX).
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "SoValue.h"
#include "jni/utf8_lenient.h"

namespace so_test {

inline std::string EscapeUnits(const char16_t* units, size_t n) {
  std::string out = "\"";
  for (size_t i = 0; i < n; ++i) {
    const char16_t c = units[i];
    if (c >= 0x20 && c < 0x7F && c != '"' && c != '\\') {
      out.push_back(static_cast<char>(c));
    } else {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned>(c));
      out += buf;
    }
  }
  out.push_back('"');
  return out;
}

inline std::string EscapeUtf8Lenient(const std::string& utf8) {
  const std::u16string units = sherpaonnx::Utf8ToUtf16Lenient(utf8.data(), utf8.size());
  return EscapeUnits(units.data(), units.size());
}

inline std::string DoubleText(double v) {
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%.17g", v);
  return buf;
}

template <class T>
std::string PackedSnapshot(const char* kind, const std::vector<T>& items, bool wire = false) {
  const auto number = [](T item) {
    if constexpr (std::is_integral_v<T>) return std::to_string(item);
    return DoubleText(item);
  };
  // Short result fixtures freeze every JS number. Keep large benchmarks compact by default.
  if (wire) {
    std::string numbers = "[";
    for (const auto item : items) {
      if (numbers.size() > 1) numbers += ",";
      numbers += kind[0] == 'f' ? "d:" : "i:";
      numbers += number(item);
    }
    return numbers + "]";
  }
  std::string out = std::string(kind) + ":[" + std::to_string(items.size());
  if (!items.empty()) out += "," + number(items.front()) + "," + number(items.back());
  return out + "]";
}

inline std::string ExpectedSnapshot(const so::Value& value, bool wire = false) {
  switch (value.kind()) {
    case so::Value::Kind::ExplicitNull:
    case so::Value::Kind::Null:
      return "null";
    case so::Value::Kind::Bool:
      return value.AsBool() ? "b:1" : "b:0";
    case so::Value::Kind::Int:
      return "i:" + std::to_string(value.AsInt());
    case so::Value::Kind::Double:
      return "d:" + DoubleText(value.AsDouble());
    case so::Value::Kind::String:
      return "s:" + EscapeUtf8Lenient(value.AsString());
    case so::Value::Kind::Float32Array:
      return PackedSnapshot("f32", value.AsFloat32Array(), wire);
    case so::Value::Kind::Int32Array:
      return PackedSnapshot("i32", value.AsInt32Array(), wire);
    case so::Value::Kind::Int64Array:
      return PackedSnapshot("i64", value.AsInt64Array(), wire);
    case so::Value::Kind::Array: {
      std::string out = "[";
      bool first = true;
      for (const auto& item : value.AsArray()) {
        if (!first) out += ",";
        first = false;
        out += ExpectedSnapshot(item, wire);
      }
      return out + "]";
    }
    case so::Value::Kind::Map: {
      std::vector<std::pair<std::string, std::string>> rows;
      for (const auto& entry : value.AsMap()) {
        if (entry.second.IsNull()) continue;
        rows.emplace_back(EscapeUtf8Lenient(entry.first), ExpectedSnapshot(entry.second, wire));
      }
      std::sort(rows.begin(), rows.end());
      std::string out = "{";
      bool first = true;
      for (const auto& row : rows) {
        if (!first) out += ",";
        first = false;
        out += row.first + "=" + row.second;
      }
      return out + "}";
    }
  }
  return "null";
}

/** The values both converters are checked with: every kind, edge numbers and strings. */
inline std::vector<std::pair<std::string, so::Value>> Samples() {
  std::vector<std::pair<std::string, so::Value>> out;
  out.emplace_back("null_root", so::Value());
  out.emplace_back("bool", so::Value::Bool(true));
  out.emplace_back("int_small", so::Value::Int(-7));
  out.emplace_back("int_past_32_bit", so::Value::Int(int64_t{1} << 40));
  out.emplace_back("int_min_32", so::Value::Int(INT32_MIN));
  out.emplace_back("double", so::Value::Double(0.1));
  out.emplace_back("string_ascii", so::Value::String("hello"));
  out.emplace_back("string_empty", so::Value::String(""));
  out.emplace_back("string_invalid_utf8", so::Value::String("a\xE6\xB5z"));
  out.emplace_back("string_emoji", so::Value::String("\xF0\x9F\x98\x80 \xC3\xA9"));

  so::Value array = so::Value::MakeArray();
  array.Push(so::Value::Int(1));
  array.Push(so::Value());
  array.Push(so::Value::String("x"));
  so::Value inner = so::Value::MakeArray();
  inner.Push(so::Value::Double(2.5));
  array.Push(std::move(inner));
  out.emplace_back("array_with_null_element", std::move(array));

  so::Value map = so::Value::MakeMap();
  map.Set("family", so::Value::String("ppocr"));
  map.Set("absent", so::Value());
  map.Set("bad\xE6key", so::Value::Bool(false));
  map.Set("count", so::Value::Int(3));
  so::Value nested = so::Value::MakeMap();
  nested.Set("value", so::Value::String("line1\nline2"));
  nested.Set("none", so::Value());
  map.Set("content", std::move(nested));
  so::Value list = so::Value::MakeArray();
  for (int i = 0; i < 5; ++i) {
    so::Value element = so::Value::MakeMap();
    element.Set("frameIndex", so::Value::Int(i));
    element.Set("checked", i % 2 == 0 ? so::Value::Bool(true) : so::Value());
    list.Push(std::move(element));
  }
  map.Set("elements", std::move(list));
  out.emplace_back("map_nested", std::move(map));
  return out;
}

/** A map of `elements` map elements (3 keys each), to compare the call counts of two sizes. */
inline so::Value ListOfMaps(int elements) {
  so::Value list = so::Value::MakeArray();
  for (int i = 0; i < elements; ++i) {
    so::Value element = so::Value::MakeMap();
    element.Set("frameIndex", so::Value::Int(i));
    element.Set("kind", so::Value::String("text"));
    element.Set("score", so::Value::Double(0.5));
    list.Push(std::move(element));
  }
  so::Value root = so::Value::MakeMap();
  root.Set("elements", std::move(list));
  return root;
}

}  // namespace so_test
