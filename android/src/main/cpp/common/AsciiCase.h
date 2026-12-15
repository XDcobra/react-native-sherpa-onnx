#pragma once

/**
 * The one ASCII lower-casing of the native code (header-only). Model detection, the Core ML option
 * parser and the image format parser all compare names and options case-insensitively; they use
 * this instead of a copy each. Only A-Z change: a byte of a multi-byte UTF-8 sequence is never
 * touched.
 */

#include <cctype>
#include <string>
#include <string_view>

namespace sherpaonnx {

inline std::string ToLower(std::string_view value) {
  std::string out(value);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

}  // namespace sherpaonnx
