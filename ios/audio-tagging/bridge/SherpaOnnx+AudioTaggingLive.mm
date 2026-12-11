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
#include "../core/AudioTaggingBridgeState.h"
#include "../pipeline/AudioTaggingOfflineLivePipelineWorker.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace {

/**
 * Stops the live pipeline of the instance, waits and drops it. False when it still runs after the
 * wait (it stays registered and tracked): a start that replaces it is rejected, never run next to
 * it on the same engine.
 */
bool StopActiveAudioTaggingLivePipeline(const std::string &instanceIdStr) {
  std::string pipelineId;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::audio_tagging::bridge::g_audio_tagging_mutex);
    auto it = sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.find(instanceIdStr);
    if (it == sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.end()) {
      return true;
    }
    pipelineId = it->second->activeLivePipelineId;
    it->second->activeLivePipelineId.clear();
  }
  if (pipelineId.empty()) {
    return true;
  }

  std::shared_ptr<StreamingPipelineWorker> worker;
  {
    std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
    auto it = g_streaming_pipelines.find(pipelineId);
    if (it != g_streaming_pipelines.end()) {
      worker = it->second;
    }
  }
  if (!worker) {
    return true;
  }

  if (!so_stop_pipeline_for_replace(pipelineId, worker)) {
    // Still running: keep it tracked so a later stop or release finds it.
    {
      std::lock_guard<std::mutex> lock(sherpaonnx::audio_tagging::bridge::g_audio_tagging_mutex);
      auto it = sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.find(instanceIdStr);
      if (it != sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.end()) it->second->activeLivePipelineId = pipelineId;
    }
    return false;
  }
  return true;
}

}  // namespace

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

  SherpaOnnxRunPipelineStartOnInstance(@"audioTagging", instanceId, @"AUDIO_TAGGING_FAILED", reject, ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"AUDIO_TAGGING_INVALID_ARGUMENT", @"instanceId is required", nil);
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

  auto taggingState = sherpaonnx::audio_tagging::bridge::LookupAudioTagging(instanceIdStr);
  if (!taggingState || !taggingState->isReady()) {
    reject(@"AUDIO_TAGGING_NOT_INITIALIZED",
           [NSString stringWithFormat:@"Audio tagging instance not found: %@", instanceId],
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
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kAudioTagging, specs, ids, 4, &lease), reject)) {
    return;
  }

  int32_t effectiveTopK = taggingState->defaultTopK;
  if (topKOpt.has_value()) {
    effectiveTopK = std::max<int32_t>(1, static_cast<int32_t>(topKOpt.value()));
  }

  try {
    if (!StopActiveAudioTaggingLivePipeline(instanceIdStr)) {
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
      taggingState,
      effectiveTopK
    );

    {
      std::lock_guard<std::mutex> lock(sherpaonnx::audio_tagging::bridge::g_audio_tagging_mutex);
      auto it = sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.find(instanceIdStr);
      if (it != sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.end()) {
        it->second->activeLivePipelineId = pipelineId;
      }
    }

    try {
      // A start() that throws leaves no registered pipeline behind.
      so_register_and_start_streaming_pipeline(self, pipelineId, worker);
    } catch (...) {
      // Nor an active pipeline id on the instance.
      std::lock_guard<std::mutex> lock(sherpaonnx::audio_tagging::bridge::g_audio_tagging_mutex);
      auto it = sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.find(instanceIdStr);
      if (it != sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.end() &&
          it->second->activeLivePipelineId == pipelineId) {
        it->second->activeLivePipelineId.clear();
      }
      throw;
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
