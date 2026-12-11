#pragma once

#import <Foundation/Foundation.h>

#include <string>

namespace punct_text_input_normalization {

// Offline CT-Transformer looks tokens up in lowercase itself and keeps the input casing in its
// output, so the offline default is "none". Online CNN-BiLSTM is trained on lowercase text, so the
// online paths default to "lower" (see SherpaOnnx+OnlinePunctuation.mm).
inline std::string resolve_mode(NSString *mode, const std::string &default_mode) {
  if (mode == nil || mode.length == 0) {
    return default_mode;
  }
  std::string resolved = mode.UTF8String ?: default_mode;
  if (resolved == "none" || resolved == "lower") {
    return resolved;
  }
  return default_mode;
}

inline std::string normalize(const std::string &text, const std::string &mode) {
  if (mode == "none" || text.empty()) {
    return text;
  }
  NSString *ns = [[NSString alloc] initWithBytes:text.data()
                                          length:text.size()
                                        encoding:NSUTF8StringEncoding];
  if (ns == nil) {
    return text;
  }
  NSString *lower = [ns lowercaseString];
  if (lower == nil) {
    return text;
  }
  return std::string(lower.UTF8String ?: "");
}

}  // namespace punct_text_input_normalization
