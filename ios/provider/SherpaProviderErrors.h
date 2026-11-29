/**
 * Execution-provider fields of the bridges: the provider that runs after the
 * init fallback (`executionProvider` in init results) and the rejection for a
 * run that failed under a provider other than cpu (`<MODULE>_PROVIDER_FAILED`,
 * with `userInfo.provider`).
 */
#pragma once

#import <Foundation/Foundation.h>
#import <React/RCTBridgeModule.h>

#include <string>

#include "ort/NativeRunGuard.h"

/** `@"cpu"` for an empty value. */
static inline NSString *SherpaExecutionProviderString(const std::string &provider) {
  if (provider.empty()) return @"cpu";
  return [NSString stringWithUTF8String:provider.c_str()] ?: @"cpu";
}

/** Error carrying `userInfo.provider` (JS: `error.userInfo.provider`). */
static inline NSError *SherpaProviderError(NSString *code, NSString *message,
                                           const std::string &executionProvider) {
  return [NSError errorWithDomain:@"SherpaOnnx"
                             code:0
                         userInfo:@{
                           NSLocalizedDescriptionKey : message ?: code,
                           @"provider" : SherpaExecutionProviderString(executionProvider),
                         }];
}

/**
 * Rejects a failed run: `errorCode` from the shared wrapper when it set one
 * (`<MODULE>_PROVIDER_FAILED` under a provider other than cpu), else
 * `defaultCode`. Provider failures carry the provider in `userInfo`.
 */
static inline void SherpaRejectRun(RCTPromiseRejectBlock reject, NSString *defaultCode,
                                   const std::string &errorCode, NSString *message,
                                   const std::string &executionProvider) {
  NSString *code = errorCode.empty() ? defaultCode
                                     : ([NSString stringWithUTF8String:errorCode.c_str()] ?: defaultCode);
  if ([code hasSuffix:@"_PROVIDER_FAILED"]) {
    reject(code, message, SherpaProviderError(code, message, executionProvider));
    return;
  }
  reject(code, message, nil);
}

/**
 * Rejects a failed run from a C++ exception message. An engine run that failed
 * under a provider other than cpu names its code at the start
 * (`<MODULE>_PROVIDER_FAILED: ...`, ort/ProviderError.h RunEngine): that code,
 * with `userInfo.provider`. Every other message keeps `defaultCode`.
 */
static inline void SherpaRejectNativeException(RCTPromiseRejectBlock reject, NSString *defaultCode,
                                               NSString *message,
                                               const std::string &executionProvider) {
  const std::string text = message != nil ? std::string([message UTF8String] ?: "") : std::string();
  if (sherpaonnx::IsProviderFailureMessage(text)) {
    NSString *code = [NSString stringWithUTF8String:text.substr(0, text.find(':')).c_str()];
    reject(code, message, SherpaProviderError(code, message, executionProvider));
    return;
  }
  reject(defaultCode, message, nil);
}
