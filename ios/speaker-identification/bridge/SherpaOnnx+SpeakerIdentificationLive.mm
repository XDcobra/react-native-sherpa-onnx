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
#include "../../speaker-embedding/core/SpeakerEmbeddingBridgeState.h"
#include "speaker-embedding-registry.h"
#include "speaker-identification-codes.h"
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

  SherpaOnnxRunPipelineStartOnInstance(@"speakerEmbedding", instanceId, @(sherpaonnx::speaker_identification::kErrLabelFailed), reject, ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@(sherpaonnx::speaker_identification::kErrInvalidArgument), @"instanceId is required", nil);
    return;
  }
  if (managerId == nil || [managerId length] == 0) {
    reject(@(sherpaonnx::speaker_identification::kErrInvalidArgument), @"managerId is required", nil);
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

  if (!std::isfinite(threshold)) {
    reject(@(sherpaonnx::speaker_identification::kErrInvalidArgument), @"options.threshold must be a finite number", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string managerIdStr = [managerId UTF8String];
  std::string audioInIdStr = (audioInLiveBufferId ? [audioInLiveBufferId UTF8String] : "");
  std::string segmentsOutIdStr = (segmentsOutLiveBufferId ? [segmentsOutLiveBufferId UTF8String] : "");
  std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
  std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];

  // Reserved, and the manager link recorded, before any lease: a destroy or re-init of the
  // extractor or the manager that runs from here on revokes the start, so it can never miss the
  // pipeline (common/SoStartReservations.h). The link is dropped again when the start fails and no
  // other pipeline of the instance runs.
  auto reservation = sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationPipelines().reserve(instanceIdStr);
  sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationTrackManager(instanceIdStr, managerIdStr);
  bool started = false;
  struct LinkGuard {
    const std::string &instanceId;
    const bool &started;
    ~LinkGuard() {
      if (!started && !sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationPipelines().isRunning(instanceId)) {
        sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationForgetInstance(instanceId);
      }
    }
  } linkGuard{instanceIdStr, started};

  // Both engines come from the shared registries (the same on Android): the extractor, then the
  // manager, each leased for the whole run of the pipeline. A destroy or re-init of either stops
  // the pipeline (the registries' quiesce steps) and the engines are released when it ended.
  auto extractor = sherpaonnx::SpeakerEmbeddingExtractors().acquire(instanceIdStr);
  if (!extractor) {
    reject(@(sherpaonnx::speaker_identification::kErrInstanceNotFound), @"Speaker embedding extractor not initialized", nil);
    return;
  }
  auto manager = sherpaonnx::SpeakerEmbeddingManagers().acquire(managerIdStr);
  if (!manager) {
    reject(@(sherpaonnx::speaker_identification::kErrManagerNotFound), @"Speaker embedding manager not found", nil);
    return;
  }

  // Buffers, in one shared check (lookup, moved, kind, state; no cursor: the worker reads
  // committed segments). In-roles first: audio in, segment in, segments out; in and out record.
  const BufSpec specs[] = {
    {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording},
    {sobuf::BufKind::LiveSeg, sobuf::Role::In, sobuf::Need::Any},
    {sobuf::BufKind::LiveSeg, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {audioInIdStr, segmentBufferIdStr, segmentsOutIdStr};
  StartLease lease;
  if (SoRejectIfFailed(
          buf_acquire_start(so_start_codes::kSpeakerIdentification, specs, ids, 3, &lease),
          reject)) {
    return;
  }

  try {
    if (!sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationPipelines().replaceActive(instanceIdStr)) {
      // The old pipeline still runs after the wait: do not run a second one on the same engine.
      reject(@(sherpaonnx::speaker_identification::kErrPipelineAlreadyRunning),
             [NSString stringWithFormat:@"Speaker identification pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
             nil);
      return;
    }
    std::string pipelineId =
      std::string("sid_live_") +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    auto worker = std::make_shared<SpeakerIdentificationOfflineLivePipelineWorker>(
      pipelineId,
      attachedEngineIdStr,
      lease.liveAudio(0),
      segmentBufferIdStr,
      audioInIdStr,
      segmentsOutIdStr,
      std::move(extractor),
      std::move(manager),
      threshold
    );

    // A start() that throws leaves no registered pipeline behind.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
    if (!reservation.commit(pipelineId)) {
      // A destroy or re-init of the extractor or the manager ran since the start began and may
      // have missed the worker: stop it and answer like a start on an engine that is gone.
      so_stop_pipeline_for_replace(pipelineId, worker);
      reject(@(sherpaonnx::speaker_identification::kErrInstanceNotFound), @"Speaker embedding extractor or manager was destroyed or re-initialized while the pipeline started", nil);
      return;
    }
    started = true;

    resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] ?: @"" });
  } catch (const std::exception &e) {
    reject(@(sherpaonnx::speaker_identification::kErrLabelFailed), [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@(sherpaonnx::speaker_identification::kErrLabelFailed), @"Failed to start SID live pipeline", nil);
  }
  });
}

@end
