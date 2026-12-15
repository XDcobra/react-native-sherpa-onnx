#pragma once

#include "../common/Utf8.h"
#include <string>

namespace sherpa_onnx {
namespace document {

/** UTF-16 code unit length of UTF-8 (matches JS String.length, including surrogates). */
inline int Utf16LengthOfUtf8(const std::string& utf8) {
  return sherpaonnx::Utf16Length(utf8);
}

inline std::string TrimWs(const std::string& s) {
  size_t a = 0;
  while (a < s.size() &&
         (s[a] == ' ' || s[a] == '\t' || s[a] == '\n' || s[a] == '\r')) {
    ++a;
  }
  size_t b = s.size();
  while (b > a &&
         (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\n' ||
          s[b - 1] == '\r')) {
    --b;
  }
  return s.substr(a, b - a);
}

inline bool IsWsOnly(const std::string& s) { return TrimWs(s).empty(); }

}  // namespace document
}  // namespace sherpa_onnx
