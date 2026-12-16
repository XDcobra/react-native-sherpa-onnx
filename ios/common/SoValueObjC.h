/**
 * SoValueObjC.h
 *
 * so::Value -> Foundation object, the one generic converter of the iOS bridges (header only; the
 * value itself is common/SoValue.h, shared with Android's jni/jni_so_value.h).
 *
 * Map -> NSDictionary, Array -> NSArray, String -> NSString (invalid UTF-8 becomes U+FFFD, as on
 * Android), Int -> NSNumber (long long), Double -> NSNumber (double), Bool -> NSNumber (BOOL). A
 * Null map entry is not put (the key is absent, as on Android); a Null array element or ExplicitNull is NSNull.
 */

#pragma once

#import <Foundation/Foundation.h>

#include <string>
#include <unordered_map>

#include "SoObjC.h"
#include "SoValue.h"

/**
 * The NSString of every map key met during one conversion, made once: a list of elements repeats
 * the same few keys, which must not allocate a string per element.
 */
class SoValueKeyCache {
 public:
  NSString *Key(const std::string &key) {
    auto it = keys_.find(key);
    if (it == keys_.end()) it = keys_.emplace(key, NSStringFromUtf8(key)).first;
    return it->second;
  }

 private:
  std::unordered_map<std::string, NSString *> keys_;
};

static inline id SoValueToObjC(const so::Value &value, SoValueKeyCache &keys) {
  switch (value.kind()) {
    case so::Value::Kind::ExplicitNull:
    case so::Value::Kind::Null:
      return [NSNull null];
    case so::Value::Kind::Bool:
      return [NSNumber numberWithBool:value.AsBool() ? YES : NO];
    case so::Value::Kind::Int:
      return [NSNumber numberWithLongLong:static_cast<long long>(value.AsInt())];
    case so::Value::Kind::Double:
      return [NSNumber numberWithDouble:value.AsDouble()];
    case so::Value::Kind::String:
      return NSStringFromUtf8(value.AsString());
    case so::Value::Kind::Float32Array: {
      const auto &items = value.AsFloat32Array();
      NSMutableArray *out = [NSMutableArray arrayWithCapacity:items.size()];
      for (float item : items) [out addObject:@(item)];
      return out;
    }
    case so::Value::Kind::Int32Array: {
      const auto &items = value.AsInt32Array();
      NSMutableArray *out = [NSMutableArray arrayWithCapacity:items.size()];
      for (int32_t item : items) [out addObject:@(item)];
      return out;
    }
    case so::Value::Kind::Int64Array: {
      const auto &items = value.AsInt64Array();
      NSMutableArray *out = [NSMutableArray arrayWithCapacity:items.size()];
      for (int64_t item : items) [out addObject:@(item)];
      return out;
    }
    case so::Value::Kind::Array: {
      const auto &items = value.AsArray();
      NSMutableArray *out = [NSMutableArray arrayWithCapacity:items.size()];
      for (const auto &item : items) [out addObject:SoValueToObjC(item, keys)];
      return out;
    }
    case so::Value::Kind::Map: {
      const auto &entries = value.AsMap();
      NSMutableDictionary *out = [NSMutableDictionary dictionaryWithCapacity:entries.size()];
      for (const auto &entry : entries) {
        if (entry.second.IsNull()) continue;
        out[keys.Key(entry.first)] = SoValueToObjC(entry.second, keys);
      }
      return out;
    }
  }
  return [NSNull null];
}

static inline id SoValueToObjC(const so::Value &value) {
  SoValueKeyCache keys;
  return SoValueToObjC(value, keys);
}

/** The NSDictionary of a Map value (an empty one for any other kind). */
static inline NSDictionary *SoValueToNSDictionary(const so::Value &value) {
  id out = SoValueToObjC(value);
  return [out isKindOfClass:[NSDictionary class]] ? out : @{};
}
