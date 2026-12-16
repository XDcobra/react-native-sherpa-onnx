#pragma once

#include <cstdint>
#include <string>

namespace sherpaonnx {

// Unicode White_Space is entirely in the BMP. A four-byte sequence or malformed
// UTF-8 always counts as text. Avoid allocating a decoded copy of each subtitle.
inline bool HasResultText(const std::string& text) {
  const auto* bytes = reinterpret_cast<const unsigned char*>(text.data());
  for (size_t i = 0; i < text.size();) {
    uint32_t cp = bytes[i++];
    if (cp < 0x80) {
      if (cp == 0x20 || (cp >= 0x09 && cp <= 0x0D)) continue;
      return true;
    }
    if (cp < 0xC2 || cp >= 0xF0) return true;
    const bool threeBytes = cp >= 0xE0;
    cp &= threeBytes ? 0x0F : 0x1F;
    for (int remaining = threeBytes ? 2 : 1; remaining; --remaining) {
      if (i == text.size() || (bytes[i] & 0xC0) != 0x80) return true;
      cp = (cp << 6) | (bytes[i++] & 0x3F);
    }
    if (threeBytes && cp < 0x800) return true;  // Overlong encoding.
    if (cp == 0x85 || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) ||
        cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000) {
      continue;
    }
    return true;
  }
  return false;
}

}  // namespace sherpaonnx
