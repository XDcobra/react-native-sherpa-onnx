#pragma once

#import <Foundation/Foundation.h>

#include "TxtUtf16Codec.h"

// Text buffer offsets count invalid bytes individually. Keep the valid UTF-8
// fast path, and use the Android content decoder for malformed slices.
inline NSString *TxtStringFromUtf8(const std::string &text) {
  if (text.empty()) return @"";
  NSString *value = [[NSString alloc] initWithBytes:text.data()
                                           length:text.size()
                                         encoding:NSUTF8StringEncoding];
  if (value) return value;
  const auto units = txt_utf16_from_utf8(text);
  return [NSString stringWithCharacters:units.data() length:units.size()];
}
