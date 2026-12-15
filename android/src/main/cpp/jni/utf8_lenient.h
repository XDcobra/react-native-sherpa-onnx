/**
 * utf8_lenient.h
 *
 * JNI-free lenient UTF-8 <-> UTF-16 conversions used by jni_utf8.h (and host tests).
 * Invalid / truncated sequences become U+FFFD; code points above U+FFFF become
 * surrogate pairs (and pairs become one 4-byte sequence on the way back).
 */
#pragma once

#include "../common/Utf8.h"

namespace sherpaonnx {

/** JNI and NSString replace a malformed run once, including a partial BPE token. */
inline std::u16string Utf8ToUtf16Lenient(const char* data, size_t size) {
  std::u16string out;
  if (!data) return out;
  out.reserve(size);
  const std::string_view text(data, size);
  for (size_t i = 0; i < size;) {
    char32_t cp;
    size_t malformed = 0;
    if (!Utf8DecodeOne(text, i, cp, &malformed)) {
      i += malformed;
      cp = 0xfffd;
    }
    Utf16Append(out, cp);
  }
  return out;
}

}  // namespace sherpaonnx
