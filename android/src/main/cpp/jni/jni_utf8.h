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
#include <optional>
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
 * or for the texts parser. Null-safe: a null jstring (or a failed GetStringChars)
 * gives an empty string. A lone surrogate becomes U+FFFD; U+0000 stays one 0x00
 * byte (see Utf16ToUtf8Lenient). The one jstring -> std::string conversion of the
 * JNI layer: a binding never calls GetStringUTFChars itself.
 */
inline std::string JStringToUtf8(JNIEnv* env, jstring value) {
  if (!value) return {};
  const jsize n = env->GetStringLength(value);
  const jchar* u = env->GetStringChars(value, nullptr);
  if (!u) return {};
  // Converting can allocate. Unpin the Java string even when the bridge catches bad_alloc.
  struct Chars {
    JNIEnv* env;
    jstring value;
    const jchar* data;
    ~Chars() { env->ReleaseStringChars(value, data); }
  } chars{env, value, u};
  return Utf16ToUtf8Lenient(reinterpret_cast<const char16_t*>(u), static_cast<size_t>(n));
}

/** An optional Java string argument: null or empty gives nullopt, else its standard UTF-8. */
inline std::optional<std::string> OptionalJStringToUtf8(JNIEnv* env, jstring value) {
  if (!value) return std::nullopt;
  std::string s = JStringToUtf8(env, value);
  if (s.empty()) return std::nullopt;
  return s;
}

}  // namespace sherpaonnx
