#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "SegmentRegistry.h"
#include "../../speaker-embedding/core/SpeakerEmbeddingBridgeState.h"
#include "../pipeline/SpeakerIdentificationOfflineLivePipelineWorker.h"
#include "sherpa-onnx-speaker-embedding-wrapper.h"

#include <cmath>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>

@implementation SherpaOnnx (SpeakerIdentificationLive)

- (void)startSpeakerIdentificationOfflineLivePipeline:(NSString *)instanceId
                                            managerId:(NSString *)managerId
                                  audioInLiveBufferId:(NSString *)audioInLiveBufferId
                              segmentsOutLiveBufferId:(NSString *)segmentsOutLiveBufferId
                                              options:(JS::NativeSherpaOnnx::SpecStartSpeakerIdentificationOfflineLivePipelineOptions &)options
                                              resolve:(RCTPromiseResolveBlock)resolve
                                               reject:(RCTPromiseRejectBlock)reject
{
  // The codegen options struct only lives for the duration of this call, so
  // copy every field into an owned local before the block runs on another queue.
  NSString *attachedSegmentationEngineId = options.attachedSegmentationEngineId();
  NSString *segmentLiveBufferId = options.segmentLiveBufferId();
  const float threshold = static_cast<float>(options.threshold());

  SherpaOnnxRunPipelineStartOnInstance(@"speakerEmbedding", instanceId, @"SPEAKER_IDENTIFICATION_LABEL_FAILED", reject, ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"SPEAKER_IDENTIFICATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (managerId == nil || [managerId length] == 0) {
    reject(@"SPEAKER_IDENTIFICATION_INVALID_ARGUMENT", @"managerId is required", nil);
    return;
  }
  if (audioInLiveBufferId == nil || [audioInLiveBufferId length] == 0) {
    reject(@"SPEAKER_IDENTIFICATION_INVALID_ARGUMENT", @"audioInLiveBufferId is required", nil);
    return;
  }
  if (segmentsOutLiveBufferId == nil || [segmentsOutLiveBufferId length] == 0) {
    reject(@"SPEAKER_IDENTIFICATION_INVALID_ARGUMENT", @"segmentsOutLiveBufferId is required", nil);
    return;
  }

  if (attachedSegmentationEngineId == nil || [attachedSegmentationEngineId length] == 0) {
    reject(@"SPEAKER_IDENTIFICATION_INVALID_ARGUMENT", @"options.attachedSegmentationEngineId is required", nil);
    return;
  }

  if (segmentLiveBufferId == nil || [segmentLiveBufferId length] == 0) {
    reject(@"SPEAKER_IDENTIFICATION_INVALID_ARGUMENT", @"options.segmentLiveBufferId is required", nil);
    return;
  }

  if (!std::isfinite(threshold)) {
    reject(@"SPEAKER_IDENTIFICATION_INVALID_ARGUMENT", @"options.threshold must be a finite number", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string managerIdStr = [managerId UTF8String];
  std::string audioInIdStr = [audioInLiveBufferId UTF8String];
  std::string segmentsOutIdStr = [segmentsOutLiveBufferId UTF8String];
  std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
  std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];

  auto extractor =
      sherpaonnx::speaker_embedding::bridge::LookupExtractor(instanceIdStr);
  if (!extractor || !extractor->isInitialized()) {
    reject(@"SPEAKER_IDENTIFICATION_INSTANCE_NOT_FOUND", @"Speaker embedding extractor not initialized", nil);
    return;
  }
  auto manager =
      sherpaonnx::speaker_embedding::bridge::LookupManager(managerIdStr);
  if (!manager || !manager->isInitialized()) {
    reject(@"SPEAKER_IDENTIFICATION_MANAGER_NOT_FOUND", @"Speaker embedding manager not found", nil);
    return;
  }

  auto inputEntry = pa_get_live_entry(audioInIdStr);
  if (!inputEntry) {
    if (pa_is_live_invalidated(audioInIdStr)) {
      reject(
        @"AUDIO_BUFFER_INVALIDATED",
        [NSString stringWithFormat:@"Input live audio buffer %@ was moved into an offline buffer and is no longer valid", audioInLiveBufferId],
        nil
      );
      return;
    }
    reject(
      @"SPEAKER_IDENTIFICATION_PIPELINE_AUDIO_BUFFER_NOT_FOUND",
      [NSString stringWithFormat:@"Input live audio buffer not found: %@", audioInLiveBufferId],
      nil
    );
    return;
  }

  auto segmentsOutEntry = seg_get_live_entry(segmentsOutIdStr);
  if (!segmentsOutEntry) {
    reject(
      @"SPEAKER_IDENTIFICATION_PIPELINE_SEGMENT_BUFFER_NOT_FOUND",
      [NSString stringWithFormat:@"Output live segment buffer not found: %@", segmentsOutLiveBufferId],
      nil
    );
    return;
  }
  (void)segmentsOutEntry;

  auto segmentInputEntry = seg_get_live_entry(segmentBufferIdStr);
  if (!segmentInputEntry) {
    reject(
      @"SPEAKER_IDENTIFICATION_PIPELINE_SEGMENT_BUFFER_NOT_FOUND",
      [NSString stringWithFormat:@"Input live segment buffer not found: %@", segmentLiveBufferId],
      nil
    );
    return;
  }
  (void)segmentInputEntry;

  try {
    std::string pipelineId =
      std::string("sid_live_") +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    auto worker = std::make_shared<SpeakerIdentificationOfflineLivePipelineWorker>(
      pipelineId,
      attachedEngineIdStr,
      inputEntry,
      segmentBufferIdStr,
      audioInIdStr,
      segmentsOutIdStr,
      std::move(extractor),
      std::move(manager),
      threshold
    );

    {
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      g_streaming_pipelines[pipelineId] = worker;
    }

    worker->start();
    so_start_streaming_pipeline_completion_watcher(self, pipelineId, worker);

    resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] ?: @"" });
  } catch (const std::exception &e) {
    reject(@"SPEAKER_IDENTIFICATION_LABEL_FAILED", [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"SPEAKER_IDENTIFICATION_LABEL_FAILED", @"Failed to start SID live pipeline", nil);
  }
  });
}

@end
