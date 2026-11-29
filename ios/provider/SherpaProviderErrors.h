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
 * Rejects a failed run for a bridge whose wrapper gives no code: under a
 * provider other than cpu the code becomes `<module>_PROVIDER_FAILED`.
 */
static inline void SherpaRejectRunUnder(RCTPromiseRejectBlock reject, NSString *defaultCode,
                                        NSString *module, NSString *message,
                                        const std::string &executionProvider) {
  if (!executionProvider.empty() && executionProvider != "cpu") {
    NSString *code = [module stringByAppendingString:@"_PROVIDER_FAILED"];
    NSString *full = [NSString stringWithFormat:@"%@ (execution provider %s)", message ?: @"",
                                                executionProvider.c_str()];
    reject(code, full, SherpaProviderError(code, full, executionProvider));
    return;
  }
  reject(defaultCode, message, nil);
}
