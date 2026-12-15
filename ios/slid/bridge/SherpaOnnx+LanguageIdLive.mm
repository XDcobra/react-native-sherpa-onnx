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
#include "init/SoInitError.h"
#include "sherpa-onnx-language-id-init.h"
#include "../pipeline/SlidOfflineLivePipelineWorker.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>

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

  SherpaOnnxRunPipelineStart(@"languageId", @"LANGUAGE_ID_FAILED", reject, ^{
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run
  // of the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce
  // step) and the engine is released when it ended.
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  const std::string instanceIdStr = SlidInstanceIdOf(instanceId);
  auto reservation = SlidLivePipelines().reserve(instanceIdStr);
  sherpaonnx::SoRegistryStatus slidStatus = sherpaonnx::SoRegistryStatus::kOk;
  auto engine = SlidEngines().acquire(instanceIdStr, &slidStatus);
  if (!engine) {
    const sherpaonnx::SoInitError error =
        sherpaonnx::SoRegistryError(slidStatus, "language identification", instanceIdStr);
    reject([NSString stringWithUTF8String:sherpaonnx::kLanguageIdCodes.codeFor(error.kind)],
           [NSString stringWithUTF8String:error.message.c_str()], nil);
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

  std::string audioInIdStr = (audioInLiveBufferId ? [audioInLiveBufferId UTF8String] : "");
  std::string textOutIdStr = (textOutLiveBufferId ? [textOutLiveBufferId UTF8String] : "");
  std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
  std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];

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
    if (!SlidLivePipelines().replaceActive(instanceIdStr)) {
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
      std::move(engine)
    );

    // A start() that throws leaves no registered pipeline behind.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
    if (!reservation.commit(pipelineId)) {
      // A destroy or re-init of the id ran since the start began and may have missed the worker.
      so_stop_pipeline_for_replace(pipelineId, worker);
      const sherpaonnx::SoInitError gone = sherpaonnx::SoRegistryError(
          sherpaonnx::SoRegistryStatus::kNotFound, "language identification", instanceIdStr);
      reject([NSString stringWithUTF8String:sherpaonnx::kLanguageIdCodes.codeFor(gone.kind)],
             [NSString stringWithUTF8String:gone.message.c_str()], nil);
      return;
    }

    resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] ?: @"" });
  } catch (const std::exception &e) {
    reject(@"LANGUAGE_ID_IDENTIFY_FAILED", [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"LANGUAGE_ID_IDENTIFY_FAILED", @"Failed to start SLID live pipeline", nil);
  }
  });
}

@end
