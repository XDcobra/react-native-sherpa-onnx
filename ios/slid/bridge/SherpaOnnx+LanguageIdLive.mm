#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"
#include "../core/LanguageIdBridgeState.h"
#include "../pipeline/SlidOfflineLivePipelineWorker.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>

namespace {
/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
SoInstancePipelines &SlidLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}
}  // namespace

@implementation SherpaOnnx (LanguageIdLive)

- (void)startLanguageIdOfflineLivePipeline:(NSString *)instanceId
                       audioInLiveBufferId:(NSString *)audioInLiveBufferId
                      textOutLiveBufferId:(NSString *)textOutLiveBufferId
                                  options:(JS::NativeSherpaOnnx::SpecStartLanguageIdOfflineLivePipelineOptions &)options
                                  resolve:(RCTPromiseResolveBlock)resolve
                                   reject:(RCTPromiseRejectBlock)reject
{
  // The codegen options struct only lives for the duration of this call, so
  // copy every field into an owned local before the block runs on another queue.
  NSString *attachedSegmentationEngineId = options.attachedSegmentationEngineId();
  NSString *segmentLiveBufferId = options.segmentLiveBufferId();
  NSString *targetOpt = options.targetSegmentLiveBufferId();

  SherpaOnnxRunPipelineStartOnInstance(@"languageId", instanceId, @"LANGUAGE_ID_FAILED", reject, ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  if (attachedSegmentationEngineId == nil || [attachedSegmentationEngineId length] == 0) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.attachedSegmentationEngineId is required", nil);
    return;
  }

  if (segmentLiveBufferId == nil || [segmentLiveBufferId length] == 0) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.segmentLiveBufferId is required", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string audioInIdStr = (audioInLiveBufferId ? [audioInLiveBufferId UTF8String] : "");
  std::string textOutIdStr = (textOutLiveBufferId ? [textOutLiveBufferId UTF8String] : "");
  std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
  std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];

  auto slidState = sherpaonnx::language_id::bridge::LookupLanguageId(instanceIdStr);
  if (!slidState || !slidState->isReady()) {
    reject(@"LANGUAGE_ID_NOT_INITIALIZED",
           [NSString stringWithFormat:@"SLID instance not found: %@", instanceId],
           nil);
    return;
  }

  std::string targetSegmentsOutIdStr;
  if (targetOpt != nil && [targetOpt length] > 0) {
    targetSegmentsOutIdStr = [targetOpt UTF8String];
  }
  // Buffers, in one shared check (lookup, moved, kind, state; no cursor: the worker reads
  // committed segments). In-roles first: audio in, segment in, text out, the optional target
  // segments; the audio in and the outputs record.
  const BufSpec specs[] = {
    {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording},
    {sobuf::BufKind::LiveSeg, sobuf::Role::In},
    {sobuf::BufKind::LiveText, sobuf::Role::Out, sobuf::Need::Recording},
    {sobuf::BufKind::LiveSeg, sobuf::Role::Out, sobuf::Need::Recording, {}, false,
     /*optional=*/true},
  };
  const std::string ids[] = {audioInIdStr, segmentBufferIdStr, textOutIdStr, targetSegmentsOutIdStr};
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kLanguageId, specs, ids, 4, &lease), reject)) {
    return;
  }

  try {
    if (!SlidLivePipelines().stopActive(instanceIdStr)) {
      // The old pipeline still runs after the wait: do not run a second one on the same engine.
      reject(@"LANGUAGE_ID_PIPELINE_ALREADY_RUNNING",
             [NSString stringWithFormat:@"Language ID pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
             nil);
      return;
    }
    std::string pipelineId =
      std::string("slid_live_") +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    auto worker = std::make_shared<SlidOfflineLivePipelineWorker>(
      pipelineId,
      attachedEngineIdStr,
      lease.liveAudio(0),
      segmentBufferIdStr,
      audioInIdStr,
      lease.liveText(2),
      targetSegmentsOutIdStr,
      std::move(slidState)
    );

    // A start() that throws leaves no registered pipeline behind.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
    SlidLivePipelines().track(instanceIdStr, pipelineId);

    resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] ?: @"" });
  } catch (const std::exception &e) {
    reject(@"LANGUAGE_ID_IDENTIFY_FAILED", [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"LANGUAGE_ID_IDENTIFY_FAILED", @"Failed to start SLID live pipeline", nil);
  }
  });
}

@end
