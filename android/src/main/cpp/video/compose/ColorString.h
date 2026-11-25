#pragma once

#include <string>

#include "compose/Scene.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * The one colour grammar of the SDK: `#rgb`, `#rgba`, `#rrggbb` or `#rrggbbaa`
 * (hex digits in either case, the `#` required), straight sRGB. Every colour
 * of the API crosses the bridge as the caller's string and is read here
 * (texts, layer borders, the canvas background, peaks images); tested on
 * `test/fixtures/color/color_strings.json`. `hasAlpha` (optional) tells whether
 * the string carried an alpha digit (pair).
 */
inline bool ParseColorString(const std::string& s, Rgba* out, bool* hasAlpha = nullptr) {
  const size_t n = s.empty() ? 0 : s.size() - 1;
  if (s.empty() || s[0] != '#' || (n != 3 && n != 4 && n != 6 && n != 8)) return false;
  int v[8];
  for (size_t i = 0; i < n; ++i) {
    const char c = s[i + 1];
    if (c >= '0' && c <= '9') {
      v[i] = c - '0';
    } else if (c >= 'a' && c <= 'f') {
      v[i] = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'F') {
      v[i] = c - 'A' + 10;
    } else {
      return false;
    }
  }
  const bool shortForm = n == 3 || n == 4;
  auto channel = [&](int k) {
    const int hi = shortForm ? v[k] : v[2 * k];
    const int lo = shortForm ? v[k] : v[2 * k + 1];
    return (hi * 16 + lo) / 255.0;
  };
  const bool alpha = n == 4 || n == 8;
  out->r = channel(0);
  out->g = channel(1);
  out->b = channel(2);
  out->a = alpha ? channel(3) : 1.0;
  if (hasAlpha != nullptr) *hasAlpha = alpha;
  return true;
}

/** The grammar as error messages name it. */
inline constexpr const char* kColorStringGrammar = "'#rgb', '#rgba', '#rrggbb' or '#rrggbbaa'";

/**
 * A colour field that is opaque by nature (a solid canvas, an RGB image: an
 * alpha digit has nothing to blend with). False with `*error` naming `field`
 * ("<field> must be …" / "<field> has no alpha: …"); the caller adds its code.
 */
inline bool ParseOpaqueColorString(const std::string& s, const std::string& field, Rgba* out,
                                   std::string* error) {
  bool alpha = false;
  if (!ParseColorString(s, out, &alpha)) {
    *error = field + " must be " + kColorStringGrammar;
    return false;
  }
  if (alpha) {
    *error = field + " has no alpha: use '#rgb' or '#rrggbb'";
    return false;
  }
  return true;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
