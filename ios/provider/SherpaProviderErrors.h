/**
 * Execution-provider fields of the bridges, mirroring Android
 * (ProviderErrors.kt):
 * - the provider that runs (`executionProvider`) and every attempt the init made
 *   (`providerAttempts`) in the init results, from the attempt report the engine's
 *   init leaves on its thread (ort/ProviderReport.h; the bridge takes it right
 *   after the init call, success or failure);
 * - the init rejection (SherpaRejectInit): `<MODULE>_PROVIDER_FAILED` (every attempt
 *   failed and the last one was not cpu; `userInfo` { provider, phase: 'init',
 *   attempts }) or `<MODULE>_INIT_FAILED` (`userInfo.attempts`); out of memory is the
 *   module's own code and never comes here;
 * - the rejection for a run that failed under a provider other than cpu
 *   (`<MODULE>_PROVIDER_FAILED`, `userInfo` { provider, phase: 'run' }).
 */
#pragma once

#import <Foundation/Foundation.h>
#import <React/RCTBridgeModule.h>

#include <string>

#include "ort/NativeRunGuard.h"
#include "ort/ProviderReport.h"

/** `@"cpu"` for an empty value. */
static inline NSString *SherpaExecutionProviderString(const std::string &provider) {
  if (provider.empty()) return @"cpu";
  return [NSString stringWithUTF8String:provider.c_str()] ?: @"cpu";
}

/** The parsed attempt report (JSON of ProviderLadderResult::ReportJson), or nil without one. */
static inline NSDictionary *SherpaParseProviderReport(const std::string &report) {
  if (report.empty()) return nil;
  NSData *data = [NSData dataWithBytes:report.data() length:report.size()];
  id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  return [parsed isKindOfClass:[NSDictionary class]] ? parsed : nil;
}

/** `providerAttempts` of an init result: the attempts of the report (an empty array without one). */
static inline NSArray *SherpaProviderAttempts(const std::string &report) {
  NSArray *attempts = SherpaParseProviderReport(report)[@"attempts"];
  return [attempts isKindOfClass:[NSArray class]] ? attempts : @[];
}

/** `providerAttempts` of the init that just ran on this thread (takes its report). */
static inline NSArray *SherpaTakeProviderAttempts() {
  return SherpaProviderAttempts(sherpa_onnx::TakeProviderReport());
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
    @"provider" : SherpaExecutionProviderString(executionProvider),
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
 * Rejects a failed run: `errorCode` from the shared wrapper when it set one
 * (`<MODULE>_PROVIDER_FAILED` under a provider other than cpu), else
 * `defaultCode`. Provider failures carry the provider in `userInfo`.
 */
static inline void SherpaRejectRun(RCTPromiseRejectBlock reject, NSString *defaultCode,
                                   const std::string &errorCode, NSString *message,
                                   const std::string &executionProvider,
                                   const std::string &report = std::string()) {
  NSString *code = errorCode.empty() ? defaultCode
                                     : ([NSString stringWithUTF8String:errorCode.c_str()] ?: defaultCode);
  if ([code hasSuffix:@"_PROVIDER_FAILED"]) {
    // A session whose own init failed (alignment: the report says so) is phase `init`.
    const bool init = [SherpaParseProviderReport(report)[@"kind"] isEqualToString:@"provider_failed"];
    reject(code, message,
           SherpaProviderError(code, message, executionProvider, init ? @"init" : @"run",
                               init ? SherpaProviderAttempts(report) : nil));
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

/** SherpaRejectInit for the init that just ran on this thread (takes its report). */
static inline void SherpaRejectInit(RCTPromiseRejectBlock reject, NSString *initCode,
                                    NSString *message, NSString *providerCode = nil) {
  SherpaRejectInit(reject, initCode, message, sherpa_onnx::TakeProviderReport(), providerCode);
}
