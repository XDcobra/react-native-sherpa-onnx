/**
 * jni_utf8.h
 *
 * Safe C++ UTF-8 -> Java String conversion for dynamic content (model output, file
 * names, error messages, JSON payloads).
 *
 * JNI's NewStringUTF expects *Modified* UTF-8 and aborts the process under CheckJNI
 * ("input is not valid Modified UTF-8") on malformed input. Model output is not
 * guaranteed to be valid UTF-8: byte-level BPE tokens can carry only part of a
 * multi-byte character (e.g. 0xE6 0xB5 without its third byte). Standard 4-byte
 * UTF-8 (emoji) is also not Modified UTF-8.
 *
 * NewJStringUtf8 decodes leniently to UTF-16 (invalid / truncated sequences become
 * U+FFFD, supplementary code points become surrogate pairs) and uses NewString.
 * Use it for every non-literal string handed to Java; literals/keys may keep
 * NewStringUTF.
 */
#pragma once

#include <jni.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "jni/utf8_lenient.h"

namespace sherpaonnx {

/** Java String from (possibly malformed) UTF-8. Never trips CheckJNI. */
inline jstring NewJStringUtf8(JNIEnv* env, const char* data, size_t size) {
  const std::u16string utf16 =
      data != nullptr ? Utf8ToUtf16Lenient(data, size) : std::u16string();
  static const jchar kEmpty = 0;
  const jchar* chars = utf16.empty()
                           ? &kEmpty
                           : reinterpret_cast<const jchar*>(utf16.data());
  return env->NewString(chars, static_cast<jsize>(utf16.size()));
}

inline jstring NewJStringUtf8(JNIEnv* env, const std::string& s) {
  return NewJStringUtf8(env, s.data(), s.size());
}

inline jstring NewJStringUtf8(JNIEnv* env, const char* s) {
  return NewJStringUtf8(env, s, s != nullptr ? std::strlen(s) : 0);
}

/**
 * A Java string as standard UTF-8. `GetStringUTFChars` gives modified UTF-8
 * (an emoji as two 3-byte surrogates), which is not valid UTF-8 in a file
 * or for the texts parser.
 */
inline std::string JStringToUtf8(JNIEnv* env, jstring value) {
  if (!value) return {};
  const jsize n = env->GetStringLength(value);
  const jchar* u = env->GetStringChars(value, nullptr);
  if (!u) return {};
  std::string out;
  out.reserve(static_cast<size_t>(n) * 2);
  for (jsize i = 0; i < n; ++i) {
    uint32_t cp = u[i];
    if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000) {
      cp = 0x10000 + ((cp - 0xD800) << 10) + (u[i + 1] - 0xDC00);
      ++i;
    }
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
  env->ReleaseStringChars(value, u);
  return out;
}

}  // namespace sherpaonnx
