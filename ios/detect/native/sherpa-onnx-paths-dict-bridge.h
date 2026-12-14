#ifndef SHERPA_ONNX_PATHS_DICT_BRIDGE_H
#define SHERPA_ONNX_PATHS_DICT_BRIDGE_H

#import <Foundation/Foundation.h>

#include <map>
#include <string>

namespace sherpaonnx {
namespace detect {
namespace bridge {

/**
 * The `paths` dictionary of a detect result, from the shared string map of its model-paths type
 * (...ModelPathsToStringMap in sherpa-onnx-model-path-fill.h; the iOS counterpart of PutPathsMap
 * on Android). Returns nil when no path is set so the caller omits the key.
 */
inline NSDictionary *PathsMapToNSDictionary(const std::map<std::string, std::string> &pathMap) {
  NSMutableDictionary *paths = [NSMutableDictionary dictionary];
  for (const auto &entry : pathMap) {
    NSString *key = [NSString stringWithUTF8String:entry.first.c_str()];
    NSString *value = [NSString stringWithUTF8String:entry.second.c_str()];
    if (key != nil && value != nil && value.length > 0) {
      paths[key] = value;
    }
  }
  return paths.count > 0 ? paths : nil;
}

/**
 * The string map of a `modelPaths` dictionary coming from JS (the input side of PathsMapToNSDictionary):
 * the non-blank string entries (trimmed), for the Fill...ModelPathsFromStringMap of the model-paths type.
 */
inline std::map<std::string, std::string> StringMapFromNSDictionary(NSDictionary *dict) {
  std::map<std::string, std::string> out;
  if (![dict isKindOfClass:[NSDictionary class]]) return out;
  for (id key in dict) {
    id value = dict[key];
    if (![key isKindOfClass:[NSString class]] || ![value isKindOfClass:[NSString class]]) continue;
    NSString *trimmed = [(NSString *)value stringByTrimmingCharactersInSet:
                                               [NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (trimmed.length == 0) continue;
    out[[(NSString *)key UTF8String]] = [trimmed UTF8String];
  }
  return out;
}

}  // namespace bridge
}  // namespace detect
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_PATHS_DICT_BRIDGE_H
