#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "SegmentRegistry.h"
#include "LiveStartCodes.h"
#include "OfflineAudioViewError.h"
#include "SoReject.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../core/DiarizationBridgeState.h"
#include "../pipeline/DiarizationStreamingPipelineWorker.h"
#include "sherpa-onnx-diarization-streaming-init.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

NSDictionary *FeedResultToDict(const sherpaonnx::StreamingDiarizationFeedResult &result) {
  NSMutableArray *segments = [NSMutableArray arrayWithCapacity:result.segments.size()];
  for (const auto &seg : result.segments) {
    [segments addObject:@{
      @"start": @(seg.start),
      @"end": @(seg.end),
      @"speaker": @(seg.speaker),
    }];
  }

  NSMutableDictionary *out = [@{
    @"success": @(result.success),
    @"segments": segments,
  } mutableCopy];

  if (!result.error.empty()) {
    out[@"error"] = [NSString stringWithUTF8String:result.error.c_str()];
  }
  if (!result.errorCode.empty()) {
    out[@"errorCode"] = [NSString stringWithUTF8String:result.errorCode.c_str()];
  }
  return out;
}

} // namespace

namespace {

using StreamingDiarizationLease = sherpaonnx::SoEngineLease<sherpaonnx::StreamingDiarizationWrapper>;

/** Rejects with the code of `error` (the diarization code row of the shared C++). */
void RejectStreamingDiarization(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kDiarizationCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

/** The lease of `iid`, or none after rejecting DIARIZATION_INVALID_ARGUMENT / DIARIZATION_INSTANCE_NOT_FOUND. */
StreamingDiarizationLease AcquireStreamingDiarizationOrReject(const std::string &iid,
                                                              RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  StreamingDiarizationLease lease = DiarizationStreamingEngines().acquire(iid, &status);
  if (!lease) RejectStreamingDiarization(reject, sherpaonnx::SoRegistryError(status, "streaming diarization", iid));
  return lease;
}

}  // namespace

@implementation SherpaOnnx (DiarizationStreaming)

- (void)initializeStreamingDiarization:(NSString *)instanceId
                               options:(NSDictionary *)options
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject {
  reject = SherpaInitReject(reject);
  const std::string iid = DiarizationInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kDiarizationCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // A converter only: the options dictionary is converted into an owned typed map (the keys are
  // the public option names, the rows of diarization/sherpa-onnx-diarization-streaming-init.h).
  sherpaonnx::OptionMap optionMap;
  std::string optionError;
  if (!SoOptionMapFromDictionary(options, &optionMap, &optionError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kDiarizationCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            "options: " + optionError, "");
    return;
  }

  SherpaOnnxRunModelLifecycle(@"streamingDiarization", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::StreamingDiarizationEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveStreamingDiarizationInit(optionMap, &config);
  sherpaonnx::StreamingDiarizationInitResult load;
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = DiarizationStreamingEngines().reinit(
        iid,
        [&](sherpaonnx::StreamingDiarizationWrapper &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { DiarizationLivePipelines().stopActive(iid); });
    error = sherpaonnx::SoRegistryError(status, "streaming diarization", iid,
                                        sherpaonnx::StreamingDiarizationLoadError(load));
  }
  if (error.failed()) {
    RCTLogWarn(@"[SherpaOnnxDiarization] initializeStreamingDiarization failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kDiarizationCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  resolve(@{
    @"success": @YES,
    @"sampleRate": @(load.sampleRate),
    @"maxSpeakers": @(load.maxSpeakers),
    @"feedSamples": @(load.feedSamples),
    @"strideSamples": @(load.strideSamples),
    @"latencySeconds": @(load.latencySeconds),
    @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
    @"providerAttempts": SherpaProviderAttempts(load.providerReport),
  });
  });
}

- (void)startStreamingDiarizationPipeline:(NSString *)instanceId
                          audioInBufferId:(NSString *)audioInBufferId
                      segmentsOutBufferId:(NSString *)segmentsOutBufferId
                                  options:(NSDictionary *)options
                                  resolve:(RCTPromiseResolveBlock)resolve
                                   reject:(RCTPromiseRejectBlock)reject {
  SherpaOnnxRunPipelineStartOnInstance(@"streamingDiarization", instanceId, @"DIARIZATION_FAILED", reject, ^{
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  const std::string instId = DiarizationInstanceIdOf(instanceId);
  auto reservation = DiarizationLivePipelines().reserve(instId);
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run
  // of the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce
  // step) and the engine is released when it ended.
  StreamingDiarizationLease wrapper = AcquireStreamingDiarizationOrReject(instId, reject);
  if (!wrapper) return;

  // An id of another kind is DIARIZATION_BUFFER_KIND_MISMATCH (an existing buffer of another kind
  // gets the same code from the shared check below), an empty one DIARIZATION_BUFFER_NOT_FOUND.
  if (audioInBufferId == nil || audioInBufferId.length == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }
  if (![audioInBufferId hasPrefix:@"live_"]) {
    reject(@"DIARIZATION_BUFFER_KIND_MISMATCH", @"audioInBufferId must be a live audio buffer (live_*)", nil);
    return;
  }
  if (segmentsOutBufferId == nil || segmentsOutBufferId.length == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"segmentsOutBufferId is required", nil);
    return;
  }
  if (![segmentsOutBufferId hasPrefix:@"seg_live_"]) {
    reject(@"DIARIZATION_BUFFER_KIND_MISMATCH", @"segmentsOutBufferId must be a live segment buffer (seg_live_*)", nil);
    return;
  }

  std::string audioInIdStr = [audioInBufferId UTF8String];
  std::string segmentsOutIdStr = [segmentsOutBufferId UTF8String];

  // Buffers, in one shared check (lookup, moved, state, the input at the model's rate) that also
  // opens the input cursor. It holds no lock when it returns.
  const int modelSampleRate = wrapper->getSampleRate();
  const BufSpec specs[] = {
      {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording,
       {modelSampleRate > 0 ? modelSampleRate : 0, 0}, /*openCursor=*/true},
      {sobuf::BufKind::LiveSeg, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {audioInIdStr, segmentsOutIdStr};
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kDiarization, specs, ids, 2, &lease),
                       reject)) {
    return;
  }

  DiarizationStreamingPipelineWorker::Config config;
  config.sampleRate = modelSampleRate;
  config.chunkSize = options[@"chunkSize"] ? [options[@"chunkSize"] intValue] : 4096;
  config.sourceAudioBufferId = audioInIdStr;
  config.segmentOutBufferId = segmentsOutIdStr;

  try {
    std::string pipelineId =
        std::string("diar_live_") +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    __weak SherpaOnnx *weakSelf = self;
    auto emitEvent = [weakSelf, instId, pipelineId](
        const std::string &type,
        const std::unordered_map<std::string, double> &numeric,
        const std::unordered_map<std::string, std::string> &text,
        const std::unordered_map<std::string, bool> &boolean) {
      SherpaOnnx *strongSelf = weakSelf;
      if (!strongSelf) return;

      NSMutableDictionary *data = [NSMutableDictionary dictionary];
      for (const auto &pair : numeric) {
        data[[NSString stringWithUTF8String:pair.first.c_str()]] = @(pair.second);
      }
      for (const auto &pair : text) {
        data[[NSString stringWithUTF8String:pair.first.c_str()]] =
            [NSString stringWithUTF8String:pair.second.c_str()];
      }
      for (const auto &pair : boolean) {
        data[[NSString stringWithUTF8String:pair.first.c_str()]] = @(pair.second);
      }

      NSDictionary *event = @{
        @"instanceId": [NSString stringWithUTF8String:instId.c_str()],
        @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()],
        @"type": [NSString stringWithUTF8String:type.c_str()],
        @"data": data,
      };

      [strongSelf sendEventWithName:@"SherpaOnnxDiarizationEvent" body:event];
    };

    if (!DiarizationLivePipelines().replaceActive(instId)) {
      // The old pipeline still runs after the wait: do not run a second one on the same engine.
      reject(@"DIARIZATION_PIPELINE_ALREADY_RUNNING",
             [NSString stringWithFormat:@"Diarization pipeline already running for instance: %@ (the previous one did not stop in time)", [NSString stringWithUTF8String:instId.c_str()]],
             nil);
      return;
    }
    auto worker = std::make_shared<DiarizationStreamingPipelineWorker>(
        std::move(wrapper), instId, lease.liveAudio(0), lease.cursor(0), config, emitEvent);
    // The worker owns the cursor from here on (it releases it even if it never runs).
    lease.claimCursor(0);
    worker->pipelineId = pipelineId;

    // Registered, started and watched in one step: a watcher that cannot start stops the worker again.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
    if (!reservation.commit(pipelineId)) {
      // A destroy or re-init of the id ran since the start began and may have missed the worker.
      so_stop_pipeline_for_replace(pipelineId, worker);
      RejectStreamingDiarization(reject, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound,
                                                                    "streaming diarization", instId));
      return;
    }

    resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] });
  } catch (const std::exception &e) {
    reject(@"DIARIZATION_FAILED", [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"DIARIZATION_FAILED", @"Failed to start streaming diarization pipeline", nil);
  }
  });
}

- (void)feedStreamingDiarization:(NSString *)instanceId
                 audioInBufferId:(NSString *)audioInBufferId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject {
  // The instance first (blank id, no usable engine: coded), leased on the module queue in call order.
  StreamingDiarizationLease lease = AcquireStreamingDiarizationOrReject(DiarizationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  auto engine = std::make_shared<StreamingDiarizationLease>(std::move(lease));

  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }

  std::string audioInIdStr = [audioInBufferId UTF8String];
  auto pcmKeep = std::make_shared<PaOfflineSampleView>();
  std::string pcmErrCode;
  std::string pcmErrMsg;
  if (!pa_acquire_offline_sample_view(audioInIdStr, -1, -1, pcmKeep.get(), &pcmErrCode, &pcmErrMsg)) {
    // Missing: DIARIZATION_BUFFER_NOT_FOUND; a file changed in place keeps its audio code. An
    // empty buffer feeds nothing (as on Android).
    SoRejectIfFailed(so_offline_audio_view_error("DIARIZATION_BUFFER_NOT_FOUND", audioInIdStr,
                                                 pcmErrCode, pcmErrMsg),
                     reject);
    return;
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"streamingDiarization", instanceId), ^{
    resolve(FeedResultToDict((*engine)->feed(pcmKeep->data, pcmKeep->count)));
  });
}

- (void)flushStreamingDiarization:(NSString *)instanceId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject {
  StreamingDiarizationLease lease = AcquireStreamingDiarizationOrReject(DiarizationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  auto engine = std::make_shared<StreamingDiarizationLease>(std::move(lease));

  dispatch_async(SherpaOnnxInstanceQueue(@"streamingDiarization", instanceId), ^{
    resolve(FeedResultToDict((*engine)->flush()));
  });
}

- (void)resetStreamingDiarization:(NSString *)instanceId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject {
  StreamingDiarizationLease lease = AcquireStreamingDiarizationOrReject(DiarizationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  lease->reset();
  resolve(nil);
}

- (void)destroyStreamingDiarization:(NSString *)instanceId
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject {
  SherpaOnnxRunModelLifecycle(@"streamingDiarization", ^{
  // Deferred-free: the id is gone at once (a new use is DIARIZATION_INSTANCE_NOT_FOUND), the live
  // pipeline stops, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is DIARIZATION_INVALID_ARGUMENT.
  const std::string iid = DiarizationInstanceIdOf(instanceId);
  const sherpaonnx::SoRegistryStatus status =
      DiarizationStreamingEngines().remove(iid, [&] { DiarizationLivePipelines().stopActive(iid); });
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    RejectStreamingDiarization(reject, sherpaonnx::SoRegistryError(status, "streaming diarization", iid));
    return;
  }
  resolve(nil);
  });
}

@end
