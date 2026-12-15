#pragma once

#if defined(__ANDROID__) || defined(__APPLE__)
#include <xlocale.h>
#else
#include <locale.h>
#endif

namespace sherpa_onnx {

// Shared, immutable process-lifetime locale. Function-local initialization is thread safe.
inline locale_t AcquireEnUsUtf8Locale() {
  static const locale_t locale = [] {
    locale_t loc = newlocale(LC_CTYPE_MASK, "en_US.UTF-8", nullptr);
    if (!loc) loc = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
    if (!loc) loc = newlocale(LC_CTYPE_MASK, "C", nullptr);
    return loc;
  }();
  return locale;
}

}  // namespace sherpa_onnx
