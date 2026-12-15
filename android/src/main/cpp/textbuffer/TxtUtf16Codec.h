#pragma once

/**
 * UTF-16 code-unit ↔ UTF-8 codecs for JNI content marshaling (T2).
 * C SoT stays UTF-8; JNI uses jchar / NewString without modified UTF-8.
 */

#include "TxtUtf16.h"

#include <cstdint>
#include <string>
#include <vector>

inline std::string txt_utf8_from_utf16(const uint16_t *units, size_t n) {
  return units ? sherpaonnx::Utf16ToUtf8Lenient(units, n) : std::string();
}

inline std::vector<uint16_t> txt_utf16_from_utf8(const std::string &utf8) {
  std::vector<uint16_t> out;
  out.reserve(utf8.size());
  for (size_t i = 0; i < utf8.size();) {
    sherpaonnx::Utf16Append(out, sherpaonnx::Utf8DecodeLenient(utf8, i));
  }
  return out;
}

/**
 * One-pass UTF-16-indexed slice → UTF-16 units (no UTF-8 substring + re-encode).
 * Same window rules as txt_utf16_slice (no splitting surrogate pairs).
 * Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (D-A2).
 */
inline std::vector<uint16_t> txt_utf16_slice_units(const std::string &utf8, int startUnits,
                                                   int maxUnits) {
  std::vector<uint16_t> out;
  if (startUnits < 0 || maxUnits <= 0) return out;
  out.reserve(static_cast<size_t>(maxUnits));

  const unsigned char *p = reinterpret_cast<const unsigned char *>(utf8.data());
  const unsigned char *end = p + utf8.size();

  int seen = 0;
  while (p < end && seen < startUnits) {
    size_t adv = 1;
    int units = 1;
    txt_utf16_advance(p, end, &adv, &units);
    if (seen + units > startUnits) {
      p += adv;
      seen += units;
      break;
    }
    p += adv;
    seen += units;
  }
  if (seen < startUnits) return out;

  size_t i = utf8.size() - static_cast<size_t>(end - p);
  while (i < utf8.size() && out.size() < static_cast<size_t>(maxUnits)) {
    const auto cp = sherpaonnx::Utf8DecodeLenient(utf8, i);
    if (cp > 0xffff && out.size() + 1 == static_cast<size_t>(maxUnits)) break;
    sherpaonnx::Utf16Append(out, cp);
  }
  return out;
}
