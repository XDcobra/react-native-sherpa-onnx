/**
 * SoOptionMap.h
 *
 * NSDictionary -> the typed OptionMap of the shared C++ (android/src/main/cpp/common/OptionMap.h),
 * the iOS twin of the Android JNI map reader: NSString stays a string, a boolean NSNumber a bool,
 * any other NSNumber a double (never printed to text), NSNull is skipped (unset). Any other value
 * type, or a non-string key, fails the conversion with a message naming the key.
 */

#pragma once

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>

#include "OptionMap.h"

#include <string>

static inline bool SoOptionMapFromDictionary(NSDictionary *dict, sherpaonnx::OptionMap *out,
                                             std::string *error) {
  if (dict == nil) return true;
  for (id key in dict) {
    if (![key isKindOfClass:[NSString class]]) {
      if (error) *error = "option map: a key is not a string";
      return false;
    }
    const std::string name([(NSString *)key UTF8String]);
    id value = dict[key];
    if (value == nil || value == [NSNull null]) continue;
    if ([value isKindOfClass:[NSString class]]) {
      (*out)[name] = sherpaonnx::OptionValue::String([(NSString *)value UTF8String]);
    } else if ([value isKindOfClass:[NSNumber class]]) {
      if (CFGetTypeID((__bridge CFTypeRef)value) == CFBooleanGetTypeID()) {
        (*out)[name] = sherpaonnx::OptionValue::Bool([(NSNumber *)value boolValue]);
      } else {
        (*out)[name] = sherpaonnx::OptionValue::Number([(NSNumber *)value doubleValue]);
      }
    } else {
      if (error) *error = "option '" + name + "' has an unsupported value type";
      return false;
    }
  }
  return true;
}
