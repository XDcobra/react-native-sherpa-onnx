#pragma once

/**
 * The one ASCII lower-casing of the native code (header-only). Model detection, the Core ML option
 * parser and the image format parser all compare names and options case-insensitively; they use
 * this instead of a copy each. Only A-Z change: a byte of a multi-byte UTF-8 sequence is never
 * touched.
 */

#include <string>
#include <string_view>

namespace sherpaonnx {

inline std::string ToLower(std::string_view value) {
  std::string out(value);
  // Explicit A-Z (not std::tolower): independent of the process locale.
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

}  // namespace sherpaonnx
