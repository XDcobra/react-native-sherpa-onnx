/**
 * SoObjC.h
 *
 * Small NSString / NSDictionary <-> C++ string helpers shared by the iOS bridges (header only).
 * StringMapFromDictionary trims values and drops empty ones. For typed options see SoOptionMap.h.
 */

#pragma once

#import <Foundation/Foundation.h>

#include <cstring>
#include <exception>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "jni/utf8_lenient.h"  // JNI-free; the same lenient UTF-16 -> UTF-8 as Android's JStringToUtf8

/**
 * Null-safe std::string -> NSString. Invalid or truncated UTF-8 is converted leniently, each bad
 * run becoming U+FFFD, exactly as Android's NewJStringUtf8 does (an empty string gives @"").
 */
static inline NSString *NSStringFromUtf8(std::string_view value) {
  if (value.empty()) return @"";
  NSString *s = [[NSString alloc] initWithBytes:value.data()
                                         length:value.size()
                                       encoding:NSUTF8StringEncoding];
  if (s != nil) return s;
  const std::u16string units = sherpaonnx::Utf8ToUtf16Lenient(value.data(), value.size());
  return [NSString stringWithCharacters:reinterpret_cast<const unichar *>(units.data())
                                 length:units.size()];
}

// Called inside @catch (...) after the NSException handler. Objective-C @catch
// cannot name a C++ type. Keep the native cause when one is available.
static inline NSString *SoCaughtExceptionMessage(NSString *fallback) noexcept {
  const auto error = std::current_exception();
  if (!error) return fallback;
  try {
    std::rethrow_exception(error);
  } catch (const std::exception &e) {
    const char *message = e.what();
    if (message && *message) return [NSString stringWithUTF8String:message] ?: fallback;
  } catch (...) {
    return fallback;
  }
  return fallback;
}

/**
 * Null-safe NSString -> std::string (nil gives an empty string). A string with a lone surrogate has
 * no UTF-8 form (UTF8String returns NULL): it is converted leniently, the surrogate becoming U+FFFD.
 */
static inline std::string Utf8FromNSString(NSString *value) {
  if (value == nil) return std::string();
  const char *utf8 = [value UTF8String];
  // UTF8String stops at an embedded NUL: take the fast path only when it covers the whole string,
  // else convert unit by unit (which keeps the NUL, as the JNI conversion does).
  if (utf8 != nullptr && std::strlen(utf8) == [value lengthOfBytesUsingEncoding:NSUTF8StringEncoding]) {
    return std::string(utf8);
  }
  const NSUInteger n = [value length];
  std::u16string units(n, u'\0');
  [value getCharacters:reinterpret_cast<unichar *>(units.data()) range:NSMakeRange(0, n)];
  return sherpaonnx::Utf16ToUtf8Lenient(units.data(), units.size());
}

/** The instance id of a bridge call: nil gives "" (which every entry point rejects as a blank id). */
static inline std::string InstanceIdOf(NSString *instanceId) { return Utf8FromNSString(instanceId); }

/** nil or empty -> nullopt, else the UTF-8 bytes (never crashes on a lone surrogate). */
static inline std::optional<std::string> OptionalUtf8String(NSString *value) {
  if (value == nil || [value length] == 0) {
    return std::nullopt;
  }
  return Utf8FromNSString(value);
}

/**
 * NSDictionary of string -> string into a std::map. Non-string keys and values are skipped, values
 * are trimmed (whitespace and newlines) and dropped when empty afterwards.
 */
static inline std::map<std::string, std::string> StringMapFromDictionary(NSDictionary *dict) {
  std::map<std::string, std::string> out;
  if (![dict isKindOfClass:[NSDictionary class]]) return out;
  NSCharacterSet *ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
  for (id key in dict) {
    if (![key isKindOfClass:[NSString class]]) continue;
    id value = dict[key];
    if (![value isKindOfClass:[NSString class]]) continue;
    NSString *trimmed = [(NSString *)value stringByTrimmingCharactersInSet:ws];
    if ([trimmed length] == 0) continue;
    out[Utf8FromNSString((NSString *)key)] = Utf8FromNSString(trimmed);
  }
  return out;
}
