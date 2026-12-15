/**
 * Execution-provider fields of the bridges, mirroring Android
 * (ProviderErrors.kt):
 * - the provider that runs (`executionProvider`) and every attempt the init made
 *   (`providerAttempts`) in the init results, from the attempt report the engine's
 *   init result carries (ProviderLadderResult::ReportJson; "" when no attempt list ran);
 * - the init rejection (SherpaRejectInit): `<MODULE>_PROVIDER_FAILED` (every attempt
 *   failed and the last one was not cpu; `userInfo` { provider, phase: 'init',
 *   attempts }) or `<MODULE>_INIT_FAILED` (`userInfo.attempts`, an empty array when no
 *   attempt was made); an init that ran out of memory is `<MODULE>_OUT_OF_MEMORY` with
 *   `userInfo.attempts` (SherpaRejectOutOfMemory); SherpaInitReject gives every other
 *   init rejection an empty `attempts`;
 * - the rejection for a run that failed under a provider other than cpu
 *   (`<MODULE>_PROVIDER_FAILED`, `userInfo` { provider, phase: 'run' }).
 */
#pragma once

#import <Foundation/Foundation.h>
#import <React/RCTBridgeModule.h>

#include <string>

#include "ort/NativeRunGuard.h"
#include "ort/ProviderLadder.h"

/** `@"cpu"` for an empty value. */
static inline NSString *SherpaExecutionProviderString(const std::string &provider) {
  if (provider.empty()) return @"cpu";
  return [NSString stringWithUTF8String:provider.c_str()] ?: @"cpu";
}

/** `@"unknown"` for an empty or non-UTF-8 provider: the value of a provider failure that names none. */
static inline NSString *SherpaFailureProviderString(const std::string &provider) {
  if (provider.empty()) return @"unknown";
  return [NSString stringWithUTF8String:provider.c_str()] ?: @"unknown";
}

/**
 * The parsed attempt report (JSON of ProviderLadderResult::ReportJson), or nil without one.
 * The report is valid UTF-8 (ValidUtf8); bytes that are not are replaced before parsing,
 * so a path or message can never make a provider failure look like a plain init failure.
 */
static inline NSDictionary *SherpaParseProviderReport(const std::string &report) {
  if (report.empty()) return nil;
  const std::string text = sherpa_onnx::ValidUtf8(report);
  NSData *data = [NSData dataWithBytes:text.data() length:text.size()];
  id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  if ([parsed isKindOfClass:[NSDictionary class]]) return parsed;
  // Not parseable at all: keep the kind and the provider, without the attempts.
  NSMutableDictionary *fallback = [NSMutableDictionary dictionary];
  for (NSString *kind in @[ @"provider_failed", @"init_failed", @"out_of_memory", @"ok" ]) {
    const std::string needle = std::string("\"kind\":\"") + kind.UTF8String + "\"";
    if (text.find(needle) != std::string::npos) {
      fallback[@"kind"] = kind;
      break;
    }
  }
  const std::string key = "\"provider\":\"";
  const size_t at = text.find(key);
  if (at != std::string::npos) {
    const size_t begin = at + key.size();
    const size_t end = text.find('"', begin);
    if (end != std::string::npos) {
      fallback[@"provider"] = [NSString stringWithUTF8String:text.substr(begin, end - begin).c_str()] ?: @"unknown";
    }
  }
  return fallback.count > 0 ? fallback : nil;
}

/** `providerAttempts` of an init result: the attempts of the report (an empty array without one). */
static inline NSArray *SherpaProviderAttempts(const std::string &report) {
  NSArray *attempts = SherpaParseProviderReport(report)[@"attempts"];
  return [attempts isKindOfClass:[NSArray class]] ? attempts : @[];
}

/**
 * Error carrying `userInfo` { provider, phase } (JS: `error.userInfo.provider`, `.phase`),
 * and `attempts` when given (init).
 */
static inline NSError *SherpaProviderError(NSString *code, NSString *message,
                                           const std::string &executionProvider,
                                           NSString *phase = @"run", NSArray *attempts = nil) {
  NSMutableDictionary *info = [NSMutableDictionary dictionaryWithDictionary:@{
    NSLocalizedDescriptionKey : message ?: code,
    @"provider" : SherpaFailureProviderString(executionProvider),
    @"phase" : phase,
  }];
  if (attempts != nil) info[@"attempts"] = attempts;
  return [NSError errorWithDomain:@"SherpaOnnx" code:0 userInfo:info];
}

/**
 * Rejects a failed engine init from the attempt report taken after it:
 * `<MODULE>_PROVIDER_FAILED` when every attempt failed and the last one was not cpu,
 * else `initCode` (`<MODULE>_INIT_FAILED`), the attempts in `userInfo`. `providerCode`
 * names the provider-failed code when it is not `initCode` with `_INIT_FAILED` replaced.
 */
static inline void SherpaRejectInit(RCTPromiseRejectBlock reject, NSString *initCode,
                                    NSString *message, const std::string &report,
                                    NSString *providerCode = nil) {
  NSDictionary *parsed = SherpaParseProviderReport(report);
  NSArray *attempts = SherpaProviderAttempts(report);
  if ([parsed[@"kind"] isEqualToString:@"provider_failed"]) {
    NSString *provider = [parsed[@"provider"] isKindOfClass:[NSString class]] ? parsed[@"provider"] : @"unknown";
    NSString *code = providerCode;
    if (code == nil) {
      NSString *base = [initCode hasSuffix:@"_INIT_FAILED"]
                           ? [initCode substringToIndex:initCode.length - @"_INIT_FAILED".length]
                           : initCode;
      code = [base stringByAppendingString:@"_PROVIDER_FAILED"];
    }
    reject(code, message,
           SherpaProviderError(code, message, std::string([provider UTF8String]), @"init", attempts));
    return;
  }
  NSError *error = [NSError errorWithDomain:@"SherpaOnnx"
                                       code:0
                                   userInfo:@{
                                     NSLocalizedDescriptionKey : message ?: initCode,
                                     @"attempts" : attempts,
                                   }];
  reject(initCode, message, error);
}

/**
 * Rejects a failed init with the code the shared C++ chose (common/init/SoInitError.h through the
 * module's code row; the bridge writes no code of its own): a `<MODULE>_PROVIDER_FAILED` gets
 * `userInfo` { provider, phase: 'init', attempts }, every other code `{ attempts }` (empty without
 * a report, e.g. an invalid option or a busy instance).
 */
static inline void SherpaRejectInitFailure(RCTPromiseRejectBlock reject, const char *code,
                                           const std::string &message, const std::string &report) {
  NSString *c = [NSString stringWithUTF8String:code ?: ""] ?: @"";
  NSString *m = [NSString stringWithUTF8String:message.c_str()] ?: c;
  NSArray *attempts = SherpaProviderAttempts(report);
  if (sherpaonnx::IsProviderFailedCode(std::string(code ?: ""))) {
    NSDictionary *parsed = SherpaParseProviderReport(report);
    NSString *provider = [parsed[@"provider"] isKindOfClass:[NSString class]] ? parsed[@"provider"] : @"unknown";
    reject(c, m, SherpaProviderError(c, m, std::string([provider UTF8String] ?: ""), @"init", attempts));
    return;
  }
  reject(c, m, [NSError errorWithDomain:@"SherpaOnnx"
                                   code:0
                               userInfo:@{NSLocalizedDescriptionKey : m, @"attempts" : attempts}]);
}

/**
 * Rejects an init that ran out of memory with `code` (`<MODULE>_OUT_OF_MEMORY`): `userInfo`
 * `{ attempts }` lists what was tried (empty without a report). The list ends there, so
 * there is no `provider` or `phase`.
 */
static inline void SherpaRejectOutOfMemory(RCTPromiseRejectBlock reject, NSString *code,
                                           NSString *message,
                                           const std::string &report = std::string()) {
  NSError *error = [NSError errorWithDomain:@"SherpaOnnx"
                                       code:0
                                   userInfo:@{
                                     NSLocalizedDescriptionKey : message ?: code,
                                     @"attempts" : SherpaProviderAttempts(report),
                                   }];
  reject(code, message, error);
}

/**
 * The reject block of an engine init: every `<MODULE>_INIT_FAILED` and `<MODULE>_OUT_OF_MEMORY`
 * rejected without `userInfo.attempts` (a failure before the first attempt: detection, a
 * missing path, an invalid configuration) gets an empty list, so `error.userInfo.attempts` of
 * an init rejection is always an array. Rejections that carry it pass through unchanged.
 */
static inline RCTPromiseRejectBlock SherpaInitReject(RCTPromiseRejectBlock reject) {
  if (reject == nil) return nil;
  return ^(NSString *code, NSString *message, NSError *error) {
    if (code != nil && ([code hasSuffix:@"_INIT_FAILED"] || [code hasSuffix:@"_OUT_OF_MEMORY"]) &&
        error.userInfo[@"attempts"] == nil) {
      NSMutableDictionary *info = [NSMutableDictionary dictionaryWithDictionary:error.userInfo ?: @{}];
      if (info[NSLocalizedDescriptionKey] == nil) info[NSLocalizedDescriptionKey] = message ?: code;
      info[@"attempts"] = @[];
      error = [NSError errorWithDomain:error.domain ?: @"SherpaOnnx" code:error.code userInfo:info];
    }
    reject(code, message, error);
  };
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
  if (sherpaonnx::IsProviderFailedCode(std::string([code UTF8String] ?: ""))) {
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
  const std::string providerCode = sherpaonnx::ProviderFailureCode(text);
  if (!providerCode.empty()) {
    NSString *code = [NSString stringWithUTF8String:providerCode.c_str()];
    reject(code, message, SherpaProviderError(code, message, executionProvider));
    return;
  }
  reject(defaultCode, message, nil);
}
