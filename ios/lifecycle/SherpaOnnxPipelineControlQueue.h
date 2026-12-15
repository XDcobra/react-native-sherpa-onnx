/**
 * SherpaOnnxPipelineControlQueue.h
 *
 * Runs live/streaming pipeline control (start, stop, flush, reset) off the React Native
 * module queue. Stopping a pipeline joins its worker thread, and flush and reset wait for
 * the worker to reach the command, so a busy decoder would hold up every other call into
 * the module (including a Stop tap).
 *
 * - Start runs on the same queue as that feature's init and destroy (the feature's model
 *   lifecycle queue, or its per-instance queue), in call order with them, so a start never
 *   sees a half-built engine and a destroy that follows waits for it.
 * - Stop, flush and reset of one pipeline share a serial queue per pipeline id. It is
 *   separate from the lifecycle queues, so a stop is never held up by a model load and a
 *   stop issued while a start is still running does not wait for it.
 *
 * A block settles its own promise; anything it throws is turned into a rejection with
 * [failCode] so the promise still settles.
 */

#import <Foundation/Foundation.h>
#import <React/RCTBridgeModule.h>
#import <exception>

#import "SherpaOnnxInferenceQueue.h"
#import "SherpaOnnxModelLifecycleQueue.h"

static inline void SherpaOnnxRunGuarded(NSString *failCode, RCTPromiseRejectBlock reject, dispatch_block_t block) {
  try {
    @try {
      block();
    } @catch (NSException *exception) {
      reject(failCode, exception.reason ?: @"unexpected native error", nil);
    } @catch (...) {
      throw;  // The outer handler preserves the C++ exception text.
    }
  } catch (const std::exception &e) {
    reject(failCode, [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(failCode, @"unexpected native error", nil);
  }
}

static inline void SherpaOnnxRunPipelineStart(NSString *feature, NSString *failCode,
                                              RCTPromiseRejectBlock reject, dispatch_block_t block) {
  SherpaOnnxRunModelLifecycle(feature, ^{
    SherpaOnnxRunGuarded(failCode, reject, block);
  });
}

/** Start for a feature whose init, destroy and inference already run on a per-instance queue. */
static inline void SherpaOnnxRunPipelineStartOnInstance(NSString *feature, NSString *instanceId, NSString *failCode,
                                                        RCTPromiseRejectBlock reject, dispatch_block_t block) {
  SherpaOnnxRunInference(feature, instanceId, ^{
    SherpaOnnxRunGuarded(failCode, reject, block);
  });
}

static inline void SherpaOnnxRunPipelineControl(NSString *pipelineId, NSString *failCode,
                                                RCTPromiseRejectBlock reject, dispatch_block_t block) {
  SherpaOnnxRunInference(@"pipelineControl", pipelineId, ^{
    SherpaOnnxRunGuarded(failCode, reject, block);
  });
}
