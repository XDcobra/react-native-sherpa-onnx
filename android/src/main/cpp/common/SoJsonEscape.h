#pragma once

#include "Utf8.h"

#include <ostream>
#include <string>
#include <string_view>

namespace so {

enum class JsonUtf8 { Preserve, ReplaceInvalidSequence, ReplaceInvalidByte };

namespace detail {

template <class Append>
void WriteJsonEscaped(std::string_view text, JsonUtf8 utf8, const Append& append) {
  constexpr char hex[] = "0123456789abcdef";
  size_t first = 0;
  for (size_t i = 0; i < text.size();) {
    const size_t at = i;
    const auto c = static_cast<unsigned char>(text[i++]);
    if (c == '"' || c == '\\' || c < 0x20) {
      if (at > first) append(text.substr(first, at - first));
      if (c < 0x20) {
        const char escaped[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
        append(std::string_view(escaped, sizeof(escaped)));
      } else {
        const char escaped[] = {'\\', static_cast<char>(c)};
        append(std::string_view(escaped, sizeof(escaped)));
      }
      first = i;
    } else if (c >= 0x80 && utf8 != JsonUtf8::Preserve) {
      i = at;
      char32_t cp;
      size_t malformed = 0;
      if (!sherpaonnx::Utf8DecodeOne(text, i, cp, &malformed)) {
        if (at > first) append(text.substr(first, at - first));
        append("\xEF\xBF\xBD");
        i += utf8 == JsonUtf8::ReplaceInvalidByte ? 1 : malformed;
        first = i;
      }
    }
  }
  if (first < text.size()) append(text.substr(first));
}

}  // namespace detail

inline void AppendSoJsonEscape(std::string& out, std::string_view text,
                               JsonUtf8 utf8 = JsonUtf8::Preserve) {
  detail::WriteJsonEscaped(text, utf8, [&](std::string_view part) { out.append(part); });
}

inline std::string SoJsonEscape(std::string_view text, JsonUtf8 utf8 = JsonUtf8::Preserve) {
  std::string out;
  out.reserve(text.size());
  AppendSoJsonEscape(out, text, utf8);
  return out;
}

inline void AppendSoJsonString(std::string& out, std::string_view text,
                               JsonUtf8 utf8 = JsonUtf8::Preserve) {
  out.push_back('"');
  AppendSoJsonEscape(out, text, utf8);
  out.push_back('"');
}

inline std::string SoJsonString(std::string_view text, JsonUtf8 utf8 = JsonUtf8::Preserve) {
  std::string out;
  out.reserve(text.size() + 2);
  AppendSoJsonString(out, text, utf8);
  return out;
}

inline void AppendSoJsonString(std::ostream& out, std::string_view text,
                               JsonUtf8 utf8 = JsonUtf8::Preserve) {
  out.put('"');
  detail::WriteJsonEscaped(text, utf8,
                          [&](std::string_view part) { out.write(part.data(), part.size()); });
  out.put('"');
}

}  // namespace so
