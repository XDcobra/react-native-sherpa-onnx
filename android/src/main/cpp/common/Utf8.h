#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace sherpaonnx {

// Encodes one code point. Parsers own their surrogate handling (notably JSON escapes).
inline void Utf8Append(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// Strict decoding leaves the cursor unchanged on failure. The bridge also needs the
// length of the malformed prefix to emit a single replacement for a partial BPE token.
inline bool Utf8DecodeOne(std::string_view s, size_t& i, char32_t& out,
                          size_t* malformed = nullptr) {
  if (i >= s.size()) return false;
  const auto lead = static_cast<unsigned char>(s[i]);
  if (lead < 0x80) {
    out = lead;
    ++i;
    return true;
  }
  const unsigned width = (lead & 0xe0) == 0xc0 ? 2 : (lead & 0xf0) == 0xe0 ? 3 :
                         (lead & 0xf8) == 0xf0 ? 4 : 1;
  char32_t cp = lead & (0x7f >> width);
  size_t used = 1;
  for (; used < width && used < s.size() - i; ++used) {
    const auto byte = static_cast<unsigned char>(s[i + used]);
    if ((byte & 0xc0) != 0x80) break;
    cp = (cp << 6) | (byte & 0x3f);
  }
  constexpr char32_t minimum[] = {0, 0, 0x80, 0x800, 0x10000};
  if (width == 1 || used != width || cp < minimum[width] || cp > 0x10ffff ||
      (cp >= 0xd800 && cp <= 0xdfff)) {
    if (malformed) *malformed = used;
    return false;
  }
  i += used;
  out = cp;
  return true;
}

// Text buffer slices on Android and iOS emit one U+FFFD per invalid byte. Generic JNI
// and NSString conversions instead emit one per malformed run (partial BPE tokens).
// Text offsets advance by one UTF-16 unit per invalid byte, including truncated tails.
// The caller must have checked i < s.size().
inline char32_t Utf8DecodeLenient(std::string_view s, size_t& i) {
  char32_t cp;
  if (Utf8DecodeOne(s, i, cp)) return cp;
  ++i;
  return 0xfffd;
}

// Map ordered offsets without rescanning the prefix. A target in the middle of a
// scalar rounds up to its end, so neither byte nor UTF-16 slices split a character.
class Utf16Walker {
 public:
  explicit Utf16Walker(std::string_view text) : text_(text) {}

  size_t ByteAt(int target) {
    while (units_ < target && byte_ < text_.size()) Step();
    return byte_;
  }

  int Utf16At(size_t target) {
    while (byte_ < target && byte_ < text_.size()) Step();
    return units_;
  }

 private:
  void Step() {
    const int width = Utf8DecodeLenient(text_, byte_) > 0xffff ? 2 : 1;
    constexpr int limit = std::numeric_limits<int>::max();
    units_ = units_ > limit - width ? limit : units_ + width;
  }

  std::string_view text_;
  size_t byte_ = 0;
  int units_ = 0;
};

inline int Utf16Length(std::string_view text) {
  size_t units = 0;
  for (size_t i = 0; i < text.size();) {
    units += Utf8DecodeLenient(text, i) > 0xffff ? 2 : 1;
  }
  constexpr int limit = std::numeric_limits<int>::max();
  return units > limit ? limit : static_cast<int>(units);
}

template <class Units>
inline void Utf16Append(Units& out, char32_t cp) {
  if (cp >= 0x10000) {
    cp -= 0x10000;
    out.push_back(static_cast<char16_t>(0xd800 + (cp >> 10)));
    cp = 0xdc00 + (cp & 0x3ff);
  }
  out.push_back(static_cast<char16_t>(cp));
}

/**
 * Lenient UTF-16 -> standard UTF-8. A surrogate pair becomes one 4-byte sequence; a lone
 * surrogate (a broken Java string) becomes U+FFFD, never the 3-byte surrogate encoding that is
 * not valid UTF-8. U+0000 is kept as the single byte 0x00 (not the modified UTF-8 0xC0 0x80), so
 * the result may hold an embedded NUL: a caller that hands it on as a C string ends it there.
 */
template <class Unit>
inline std::string Utf16ToUtf8Lenient(const Unit* data, size_t size) {
  std::string out;
  out.reserve(size * 2);
  for (size_t i = 0; i < size; ++i) {
    uint32_t cp = data[i];
    if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < size && data[i + 1] >= 0xDC00 &&
        data[i + 1] < 0xE000) {
      cp = 0x10000 + ((cp - 0xD800) << 10) + (data[i + 1] - 0xDC00);
      ++i;
    } else if (cp >= 0xD800 && cp < 0xE000) {
      cp = 0xFFFD;
    }
    Utf8Append(out, cp);
  }
  return out;
}

}  // namespace sherpaonnx
