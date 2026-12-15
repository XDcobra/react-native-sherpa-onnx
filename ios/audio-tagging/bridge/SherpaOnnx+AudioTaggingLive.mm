#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"
#include "init/SoInitError.h"
#include "sherpa-onnx-audio-tagging-init.h"
#include "../core/AudioTaggingBridgeState.h"
#include "../pipeline/AudioTaggingOfflineLivePipelineWorker.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

@implementation SherpaOnnx (AudioTaggingLive)

- (void)startAudioTaggingOfflineLivePipeline:(NSString *)instanceId
                         audioInLiveBufferId:(NSString *)audioInLiveBufferId
                        textOutLiveBufferId:(NSString *)textOutLiveBufferId
                                    options:(JS::NativeSherpaOnnx::SpecStartAudioTaggingOfflineLivePipelineOptions &)options
                                    resolve:(RCTPromiseResolveBlock)resolve
                                     reject:(RCTPromiseRejectBlock)reject
{
  // The codegen options struct only lives for the duration of this call, so
  // copy every field into an owned local before the block runs on another queue.
  NSString *attachedSegmentationEngineId = options.attachedSegmentationEngineId();
  NSString *segmentLiveBufferId = options.segmentLiveBufferId();
  NSString *targetOpt = options.targetSegmentLiveBufferId();
  auto topKOpt = options.topK();

  SherpaOnnxRunPipelineStart(@"audioTagging", @"AUDIO_TAGGING_FAILED", reject, ^{
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run
  // of the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce
  // step) and the engine is released when it ended.
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  const std::string instanceIdStr = AudioTaggingInstanceIdOf(instanceId);
  auto reservation = AudioTaggingLivePipelines().reserve(instanceIdStr);
  sherpaonnx::SoRegistryStatus atStatus = sherpaonnx::SoRegistryStatus::kOk;
  auto engine = AudioTaggingEngines().acquire(instanceIdStr, &atStatus);
  if (!engine) {
    const sherpaonnx::SoInitError error =
        sherpaonnx::SoRegistryError(atStatus, "audio tagging", instanceIdStr);
    reject([NSString stringWithUTF8String:sherpaonnx::kAudioTaggingCodes.codeFor(error.kind)],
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
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kAudioTagging, specs, ids, 4, &lease), reject)) {
    return;
  }

  int32_t effectiveTopK = engine->defaultTopK();
  if (topKOpt.has_value()) {
    effectiveTopK = std::max<int32_t>(1, static_cast<int32_t>(topKOpt.value()));
  }

  try {
    if (!AudioTaggingLivePipelines().replaceActive(instanceIdStr)) {
      // The old pipeline still runs after the wait: do not run a second one on the same engine.
      reject(@"AUDIO_TAGGING_PIPELINE_ALREADY_RUNNING",
             [NSString stringWithFormat:@"Audio tagging pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
             nil);
      return;
    }

    std::string pipelineId =
      std::string("at_live_") +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    auto worker = std::make_shared<AudioTaggingOfflineLivePipelineWorker>(
      pipelineId,
      attachedEngineIdStr,
      lease.liveAudio(0),
      segmentBufferIdStr,
      audioInIdStr,
      lease.liveText(2),
      targetSegmentsOutIdStr,
      std::move(engine),
      effectiveTopK
    );

    // A start() that throws leaves no registered pipeline behind.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
    if (!reservation.commit(pipelineId)) {
      // A destroy or re-init of the id ran since the start began and may have missed the worker.
      so_stop_pipeline_for_replace(pipelineId, worker);
      const sherpaonnx::SoInitError gone = sherpaonnx::SoRegistryError(
          sherpaonnx::SoRegistryStatus::kNotFound, "audio tagging", instanceIdStr);
      reject([NSString stringWithUTF8String:sherpaonnx::kAudioTaggingCodes.codeFor(gone.kind)],
             [NSString stringWithUTF8String:gone.message.c_str()], nil);
      return;
    }

    resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] ?: @"" });
  } catch (const std::exception &e) {
    reject(@"AUDIO_TAGGING_TAG_FAILED", [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"AUDIO_TAGGING_TAG_FAILED", @"Failed to start audio tagging live pipeline", nil);
  }
  });
}

@end
