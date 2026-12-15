#pragma once

#include <string>

namespace sherpaonnx {

// Blank diagnostics are absent. Preserve all whitespace in a nonblank message.
inline bool HasResultText(const std::string& text) {
  return text.find_first_not_of(" \t\n\r\f\v") != std::string::npos;
}

}  // namespace sherpaonnx
