/**
 * SoReject.h
 *
 * The one way a coded native failure reaches a promise on iOS: code and message come apart
 * from the shared C++ (`SoError` / `SoCodedError`, android/src/main/cpp/common/SoError.h), so
 * no bridge parses error text. Call these after the C++ call returned, never under a registry
 * or entry lock (the shared buffer checks hold none when they return).
 */

#pragma once

#import <Foundation/Foundation.h>
#import <React/RCTBridgeModule.h>

#include "SoError.h"
#include "init/SoGuardedReinit.h"
#include "init/SoInitError.h"

#include <string>
#include <utility>

/**
 * NSString of native UTF-8 text. Text that is not valid UTF-8 (a model name, a path or a message
 * built from user data) keeps all valid characters and gets U+FFFD per invalid byte, so the
 * message is never dropped; `fallback` is only for a null pointer.
 */
static inline NSString *SoNSString(const char *utf8, NSString *fallback) {
  if (utf8 == nullptr) return fallback;
  NSString *s = [NSString stringWithUTF8String:utf8];
  if (s != nil) return s;
  NSMutableString *lossy = [NSMutableString string];
  const unsigned char *p = reinterpret_cast<const unsigned char *>(utf8);
  while (*p != 0) {
    // Length and range of the sequence starting here (RFC 3629: no overlong, no surrogates).
    size_t len = 0;
    unsigned char lo2 = 0x80, hi2 = 0xBF;
    if (*p < 0x80) {
      len = 1;
    } else if (*p >= 0xC2 && *p <= 0xDF) {
      len = 2;
    } else if (*p >= 0xE0 && *p <= 0xEF) {
      len = 3;
      if (*p == 0xE0) lo2 = 0xA0;
      if (*p == 0xED) hi2 = 0x9F;
    } else if (*p >= 0xF0 && *p <= 0xF4) {
      len = 4;
      if (*p == 0xF0) lo2 = 0x90;
      if (*p == 0xF4) hi2 = 0x8F;
    }
    bool valid = len > 0;
    for (size_t k = 1; valid && k < len; ++k) {
      if (p[k] == 0) {
        valid = false;
      } else if (k == 1) {
        valid = p[k] >= lo2 && p[k] <= hi2;
      } else {
        valid = (p[k] & 0xC0) == 0x80;
      }
    }
    NSString *piece = valid ? [[NSString alloc] initWithBytes:p
                                                       length:len
                                                     encoding:NSUTF8StringEncoding]
                            : nil;
    if (piece != nil) {
      [lossy appendString:piece];
      p += len;
    } else {
      [lossy appendString:@"\uFFFD"];
      ++p;
    }
  }
  return lossy;
}

/**
 * The NSError of a failed buffer check of a start: its userInfo reaches JS as `userInfo`
 * (`bufferId`, `bufferRole` `input` / `output` / `auxiliary`, `bufferKind` `liveAudio` / ...).
 * nil when the error names no buffer.
 */
static inline NSError *SoBufferError(const SoError &error) {
  if (error.bufferRole == nullptr) return nil;
  return [NSError errorWithDomain:@"SherpaOnnx"
                             code:0
                         userInfo:@{
                           @"bufferId" : SoNSString(error.bufferId.c_str(), @""),
                           @"bufferRole" : SoNSString(error.bufferRole, @""),
                           @"bufferKind" : SoNSString(error.bufferKind, @""),
                         }];
}

/**
 * Rejects with the error's code and message (and the failing buffer in userInfo) and returns
 * YES; returns NO on success. A nil `reject` (malformed call) only logs and still returns YES.
 */
static inline BOOL SoRejectIfFailed(const SoError &error, RCTPromiseRejectBlock reject) {
  if (!error) return NO;
  if (reject == nil) {
    // A TurboModule method called with too few arguments gets no promise blocks; a nil call
    // must never crash the app.
    NSLog(@"[SherpaOnnx] %s: %s (no reject block, malformed call)", error.code, error.message.c_str());
    return YES;
  }
  reject(SoNSString(error.code, @"PIPELINE_FAILED"),
         SoNSString(error.message.c_str(), @"Native error"), SoBufferError(error));
  return YES;
}

/** The userInfo NSError of a caught `SoCodedError` that names a buffer; nil otherwise. */
static inline NSError *SoBufferErrorOf(const SoCodedError &error) {
  if (error.bufferRole() == nullptr) return nil;
  return [NSError errorWithDomain:@"SherpaOnnx"
                             code:0
                         userInfo:@{
                           @"bufferId" : SoNSString(error.bufferId().c_str(), @""),
                           @"bufferRole" : SoNSString(error.bufferRole(), @""),
                           @"bufferKind" : SoNSString(error.bufferKind(), @""),
                         }];
}

/** Rejects a caught `SoCodedError` with its code and message (and the buffer it names). */
static inline void SoRejectCoded(const SoCodedError &error, RCTPromiseRejectBlock reject) {
  if (reject == nil) {
    NSLog(@"[SherpaOnnx] %s: %s (no reject block, malformed call)", error.code().c_str(), error.message());
    return;
  }
  reject(SoNSString(error.code().c_str(), @"PIPELINE_FAILED"),
         SoNSString(error.message(), @"Native error"), SoBufferErrorOf(error));
}

// Lifecycle codes are ASCII literals from the same module's code row.
static inline NSString *SoLifecycleCode(const char *code, const char *fallback) {
  return [NSString stringWithUTF8String:code != nullptr ? code : fallback];
}

/**
 * Rejects with the code of a failed init or instance lookup: the module's code row (`codes`,
 * e.g. kKwsCodes) picks the code of `error.kind`, never a literal in a bridge. The message keeps all
 * valid characters (see SoNSString).
 */
static inline void SoRejectInitError(RCTPromiseRejectBlock reject, const sherpaonnx::SoModuleCodes &codes,
                                     const sherpaonnx::SoInitError &error) {
  if (reject == nil) {
    NSLog(@"[SherpaOnnx] %s: %s (no reject block, malformed call)", codes.codeFor(error.kind), error.message.c_str());
    return;
  }
  reject(SoLifecycleCode(codes.codeFor(error.kind), codes.initFailed),
         SoNSString(error.message.c_str(), @"Native error"), nil);
}

/**
 * `registry.remove(id, quiesce)` (destroy) for a bridge: YES with `*status`; NO after rejecting
 * with the module's OOM or destroy code when release or quiesce throws. No C++ exception leaves
 * the lifecycle block.
 */
template <class Engine, class Quiesce>
static inline BOOL SoRemoveOrReject(RCTPromiseRejectBlock reject, const sherpaonnx::SoModuleCodes &codes,
                                    sherpaonnx::SoEngineRegistry<Engine> &registry, const std::string &id,
                                    Quiesce &&quiesce, sherpaonnx::SoRegistryStatus *status) {
  sherpaonnx::NativeRunFailure failure;
  if (sherpaonnx::SoRemoveGuarded(registry, id, std::forward<Quiesce>(quiesce), status, &failure)) return YES;
  if (reject != nil) {
    reject(SoLifecycleCode(codes.destroyError(failure.outOfMemory), codes.destroyFailed),
           SoNSString(failure.message.c_str(), @"destroy failed"), nil);
  }
  return NO;
}
