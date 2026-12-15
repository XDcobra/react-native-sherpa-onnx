/**
 * SoOptionMap.h
 *
 * NSDictionary -> the typed OptionMap of the shared C++ (android/src/main/cpp/common/OptionMap.h),
 * the iOS twin of the Android JNI map reader: NSString stays a string, a boolean NSNumber a bool,
 * any other NSNumber a double (never printed to text), NSNull is skipped (unset). Any other value
 * type (an array, a dictionary, ...) becomes an "unsupported" entry that the shared parsers reject;
 * a non-string key fails the conversion.
 */

#pragma once

#import <CoreFoundation/CoreFoundation.h>
#import <Foundation/Foundation.h>

#include "OptionMap.h"
#include "SoObjC.h"

#include <optional>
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
      // An array, a dictionary, ...: kept as an unsupported entry, which the shared parsers
      // reject with one message, exactly like the Android converter.
      (*out)[name] = sherpaonnx::OptionValue::Unsupported();
    }
  }
  return true;
}

/**
 * The codegen options struct of an init only lives for the duration of the call, so each bridge
 * copies its fields into an owned OptionMap with these: a field the caller did not set (nil / no
 * value) is not put, so the shared Resolve takes its default. The keys are the public option names.
 */
static inline void SoPut(sherpaonnx::OptionMap &map, const char *key, NSString *value) {
  if (value != nil) map[key] = sherpaonnx::OptionValue::String(Utf8FromNSString(value));
}

static inline void SoPut(sherpaonnx::OptionMap &map, const char *key, std::optional<double> value) {
  if (value.has_value()) map[key] = sherpaonnx::OptionValue::Number(*value);
}

static inline void SoPut(sherpaonnx::OptionMap &map, const char *key, std::optional<bool> value) {
  if (value.has_value()) map[key] = sherpaonnx::OptionValue::Bool(*value);
}

/**
 * The `modelPaths` option (an NSDictionary or nil/absent) as an OptionMap. False with `*error`
 * ("modelPaths: ...") when it holds a non-string key; the bridge rejects with the module's
 * invalid-argument code.
 */
static inline bool SoModelPathsFromObject(id raw, sherpaonnx::OptionMap *out, std::string *error) {
  if (![raw isKindOfClass:[NSDictionary class]]) return true;
  std::string detail;
  if (SoOptionMapFromDictionary((NSDictionary *)raw, out, &detail)) return true;
  if (error) *error = "modelPaths: " + detail;
  return false;
}
