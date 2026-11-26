// Fault injection for the example app's device checks. Compiled only with
// SHERPA_ONNX_TEST_FAULTS=1 (podspec, ENV['SHERPA_ONNX_TEST_FAULTS'] in the
// Podfile): a consumer build has no such module.
#if SHERPA_ONNX_TEST_FAULTS

#import <React/RCTBridgeModule.h>

#include "preview/PreviewPlayer.h"

#include <string>

using sherpa_onnx::video::preview::PreviewRegistry;

@interface SherpaOnnxPreviewTestFaults : NSObject <RCTBridgeModule>
@end

@implementation SherpaOnnxPreviewTestFaults

RCT_EXPORT_MODULE(SherpaOnnxPreviewTestFaults)

+ (BOOL)requiresMainQueueSetup {
  return NO;
}

// The player's sound output reports a failure `afterMs` from now, as a dead
// output does (`audioUnavailable` `outputFailed`, the picture goes on).
RCT_EXPORT_METHOD(failAudioOutput:(NSString *)playerId
                  afterMs:(double)afterMs
                  resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject) {
  auto p = PreviewRegistry::Instance().Get(playerId ? [playerId UTF8String] : "");
  if (!p) {
    reject(@"VIDEO_PREVIEW_NOT_FOUND", @"player not found", nil);
    return;
  }
  p->FailAudioOutputAfter(static_cast<int64_t>(afterMs));
  resolve(nil);
}

@end

#endif  // SHERPA_ONNX_TEST_FAULTS
