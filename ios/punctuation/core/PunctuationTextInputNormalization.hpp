#pragma once

#import <Foundation/Foundation.h>

#include <string>

#include "punct-text-input-mode.h"
#include "SoObjC.h"

namespace punct_text_input_normalization {

// The mode names and per-family defaults live in punctuation/punct-text-input-mode.h (shared with
// Kotlin through a guard test); only the Unicode lowercasing below is platform code.
using sherpaonnx::punct_text::kDefaultInputModeOffline;
using sherpaonnx::punct_text::kDefaultInputModeOnline;

inline std::string resolve_mode(NSString *mode, const char *default_mode) {
  const auto raw = Utf8FromNSString(mode);
  return sherpaonnx::punct_text::ResolvePunctuationTextInputMode(
      raw.find('\0') == std::string::npos ? raw.c_str() : nullptr, default_mode);
}

inline std::string normalize(const std::string &text, const std::string &mode) {
  if (mode == sherpaonnx::punct_text::kInputModeNone || text.empty()) {
    return text;
  }
  NSString *ns = [[NSString alloc] initWithBytes:text.data()
                                          length:text.size()
                                        encoding:NSUTF8StringEncoding];
  if (ns == nil) {
    return text;
  }
  NSString *lower = [ns lowercaseStringWithLocale:nil];
  if (lower == nil) {
    return text;
  }
  return Utf8FromNSString(lower);
}

}  // namespace punct_text_input_normalization
