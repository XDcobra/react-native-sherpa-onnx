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

#include <string>

/** NSString of native UTF-8 text; text that is not valid UTF-8 becomes `fallback`. */
static inline NSString *SoNSString(const char *utf8, NSString *fallback) {
  if (utf8 == nullptr) return fallback;
  NSString *s = [NSString stringWithUTF8String:utf8];
  return s != nil ? s : fallback;
}

/** Rejects with the error's code and message and returns YES; returns NO on success. */
static inline BOOL SoRejectIfFailed(const SoError &error, RCTPromiseRejectBlock reject) {
  if (!error) return NO;
  reject(SoNSString(error.code, @"PIPELINE_FAILED"),
         SoNSString(error.message.c_str(), @"Native error"), nil);
  return YES;
}

/** Rejects a caught `SoCodedError` with its code and message. */
static inline void SoRejectCoded(const SoCodedError &error, RCTPromiseRejectBlock reject) {
  reject(SoNSString(error.code().c_str(), @"PIPELINE_FAILED"),
         SoNSString(error.message(), @"Native error"), nil);
}
