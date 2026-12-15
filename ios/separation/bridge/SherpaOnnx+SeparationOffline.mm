#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "OfflineRunCodes.h"
#include "SoReject.h"
#include "PaAdoptProducerAudio.h"
#include "sherpa-onnx-separation-init.h"
#include "sherpa-onnx-separation-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"
#include "../SeparationOfflineLivePipelineWorker.h"
#include "SegmentRegistry.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include <chrono>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

namespace {

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every use below holds a
// lease while it touches the engine; a live pipeline holds one for its run.
sherpaonnx::SoEngineRegistry<sherpaonnx::SeparationWrapper> g_separation_engines;
using SeparationLease = sherpaonnx::SoEngineLease<sherpaonnx::SeparationWrapper>;

/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
SoInstancePipelines &SeparationLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

std::string SeparationInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

/** Rejects with the code of `error` (the separation code row of the shared C++). */
void RejectSeparation(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kSeparationCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

/** The lease of `iid`, or none after rejecting SEPARATION_INVALID_ARGUMENT / SEPARATION_INSTANCE_NOT_FOUND. */
SeparationLease AcquireSeparationOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  SeparationLease lease = g_separation_engines.acquire(iid, &status);
  if (!lease) RejectSeparation(reject, sherpaonnx::SoRegistryError(status, "separation", iid));
  return lease;
}

}  // namespace

@implementation SherpaOnnx (Separation)

static NSString *const kOfflineOomCode = @"SEPARATION_OUT_OF_MEMORY";
static NSString *const kOfflineSeparationOomMessage =
    @"Not enough memory for offline source separation. Please use a streaming mode for large inputs. "
    @"Alternatively, use the segmentation engine to process smaller segments with offline models "
    @"(see docs/segmentation-engine.md).";

- (void)initializeSeparation:(NSString *)instanceId
                     options:(JS::NativeSherpaOnnx::SeparationInitBridgeOptions &)options
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const std::string iid = SeparationInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSeparationCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of separation/sherpa-onnx-separation-init.h,
  // guarded by jest against the codegen spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  const auto putString = [&](const char *key, NSString *value) {
    if (value != nil) optionMap[key] = sherpaonnx::OptionValue::String([value UTF8String]);
  };
  const auto putNumber = [&](const char *key, std::optional<double> value) {
    if (value.has_value()) optionMap[key] = sherpaonnx::OptionValue::Number(*value);
  };
  putString("initMode", options.initMode());
  putString("modelDir", options.modelDir());
  putString("modelType", options.modelType());
  putString("quantization", options.quantization());
  putNumber("numThreads", options.numThreads());
  putString("provider", options.provider());
  if (const auto debug = options.debug(); debug.has_value()) {
    optionMap["debug"] = sherpaonnx::OptionValue::Bool(*debug);
  }
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  id pathsRaw = options.modelPaths();
  if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
      !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, &pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSeparationCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            "modelPaths: " + pathError, "");
    return;
  }

  SherpaOnnxRunModelLifecycle(@"separation", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::SeparationEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveSeparationInit(optionMap, pathMap, &config);
  sherpaonnx::SeparationInitializeResult load;
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = g_separation_engines.reinit(
        iid,
        [&](sherpaonnx::SeparationWrapper &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { SeparationLivePipelines().stopActive(iid); });
    error = sherpaonnx::SoRegistryError(status, "separation", iid, sherpaonnx::SeparationLoadError(load));
  }
  if (error.failed()) {
    RCTLogWarn(@"[SherpaOnnxSeparation] initializeSeparation failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kSeparationCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  NSMutableArray *detectedModelsArray = [NSMutableArray array];
  for (const auto &model : load.detectedModels) {
    [detectedModelsArray addObject:@{
      @"type": [NSString stringWithUTF8String:model.type.c_str()] ?: @"",
      @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()] ?: @""
    }];
  }
  resolve(@{
    @"success": @YES,
    @"detectedModels": detectedModelsArray,
    @"modelType": [NSString stringWithUTF8String:load.modelType.c_str()] ?: @"unknown",
    @"sampleRate": @(load.sampleRate),
    @"numStems": @(load.numStems),
    @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
    @"providerAttempts": SherpaProviderAttempts(load.providerReport),
  });
    });
}

- (void)separateOfflineAudioBuffers:(NSString *)instanceId
                    audioInBufferId:(NSString *)audioInBufferId
                 audioOutBufferIds:(NSArray<NSString *> *)audioOutBufferIds
                       operationId:(NSString *)operationId
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded), then the arguments. Leased here, on the
  // module queue, in call order: a re-init that follows waits for the run (or answers busy), a
  // destroy resolves at once and the engine is released when the run ends.
  const std::string instanceIdStr = SeparationInstanceIdOf(instanceId);
  SeparationLease lease = AcquireSeparationOrReject(instanceIdStr, reject);
  if (!lease) return;
  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(@"SEPARATION_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }
  if (audioOutBufferIds == nil || audioOutBufferIds.count == 0) {
    reject(@"SEPARATION_BUFFER_NOT_FOUND", @"audioOutBufferIds is required", nil);
    return;
  }
  std::string audioInId = [audioInBufferId UTF8String];
  auto engine = std::make_shared<SeparationLease>(std::move(lease));
  const int expectedStems = (*engine)->getNumStems();
  if (static_cast<NSInteger>(expectedStems) != (NSInteger)audioOutBufferIds.count) {
    reject(@"SEPARATION_STEM_COUNT_MISMATCH",
           [NSString stringWithFormat:@"Expected %d output buffers, got %lu",
                                      expectedStems,
                                      (unsigned long)audioOutBufferIds.count],
           nil);
    return;
  }
  SherpaOnnxRunInference(@"separation", instanceId, ^{

  // The one order of the offline runs (common/OfflineRunCodes.h): the input (kind, existence,
  // not empty), then every stem output (an empty in-memory offline buffer).
  std::vector<std::string> audioOutIds;
  audioOutIds.reserve(audioOutBufferIds.count);
  for (NSString *outId in audioOutBufferIds) {
    if (outId == nil || [outId length] == 0) {
      reject(@"SEPARATION_BUFFER_NOT_FOUND", @"Output buffer id is empty", nil);
      return;
    }
    audioOutIds.push_back([outId UTF8String]);
  }

  @try {
    PaOfflineSampleView pcmView;
    sherpaonnx::SeparationProcessResult processResult;
    std::string runProvider = "cpu";
    try {
      if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSeparation, audioInId, -1, -1,
                                                    &pcmView),
                           reject)) {
        return;
      }
      for (const std::string &outId : audioOutIds) {
        if (SoRejectIfFailed(so_check_offline_audio_out(so_offline_run::kSeparation, outId, true),
                             reject)) {
          return;
        }
      }

      // With an operationId, forward the (throttled) chunk progress as `separationProgress`
      // events; JS matches them by operationId.
      sherpaonnx::SeparationProgressFn onProgress;
      NSString *progressOpId =
          (operationId != nil && [operationId length] > 0) ? [operationId copy] : nil;
      if (progressOpId != nil) {
        __weak SherpaOnnx *weakSelf = self;
        NSString *progressInstanceId = [instanceId copy];
        onProgress = [weakSelf, progressOpId, progressInstanceId](int32_t done, int32_t total) {
          NSDictionary *body = @{
            @"operationId": progressOpId,
            @"instanceId": progressInstanceId,
            @"done": @(done),
            @"total": @(total),
          };
          dispatch_async(dispatch_get_main_queue(), ^{
            SherpaOnnx *emitter = weakSelf;
            if (!emitter) {
              return;
            }
            [emitter sendEventWithName:@"separationProgress" body:body];
          });
        };
      }

      // The wrapper serializes the runs of its engine.
      processResult = (*engine)->processMonoSamples(
          pcmView.data, static_cast<int32_t>(pcmView.count), pcmView.sampleRate, onProgress);
      runProvider = (*engine)->executionProvider();
    } catch (const std::bad_alloc &) {
      reject(kOfflineOomCode, kOfflineSeparationOomMessage, nil);
      return;
    }

    if (!processResult.success) {
      if (processResult.outOfMemory) {
        reject(kOfflineOomCode, kOfflineSeparationOomMessage, nil);
        return;
      }
      NSString *errorMsg = processResult.error.empty()
          ? @"Failed to separate audio"
          : [NSString stringWithUTF8String:processResult.error.c_str()];
      SherpaRejectRun(reject, @"SEPARATION_FAILED", processResult.errorCode, errorMsg, runProvider);
      return;
    }

    if (processResult.stems.size() != audioOutIds.size()) {
      reject(@"SEPARATION_FAILED", @"Native separation stem count mismatch", nil);
      return;
    }

    for (size_t i = 0; i < processResult.stems.size(); ++i) {
      const std::string &outId = audioOutIds[i];
      std::string adoptErrCode;
      std::string adoptErrMsg;
      // The stem is at the model rate; label the (possibly differently labelled) output buffer with it.
      if (!pa_adopt_producer_audio_if_empty(outId, processResult.stems[i], &adoptErrCode, &adoptErrMsg)) {
        reject(@"SEPARATION_OUTPUT_NOT_EMPTY",
               [NSString stringWithFormat:@"Output buffer was populated concurrently: %@",
                                          [NSString stringWithUTF8String:outId.c_str()]],
               nil);
        return;
      }
      pa_upgradeToMmapIfNeeded(outId);
    }

    resolve(nil);
  } @catch (NSException *exception) {
    NSString *reason = exception.reason ?: @"";
    NSString *reasonLower = [reason lowercaseString];
    if ([reasonLower containsString:@"memory"] || [reasonLower containsString:@"alloc"]) {
      reject(kOfflineOomCode, kOfflineSeparationOomMessage, nil);
      return;
    }
    reject(@"SEPARATION_FAILED",
           [NSString stringWithFormat:@"Separation failed: %@", reason],
           nil);
  } @catch (...) {
    NSString *reason = @"unexpected native error" ?: @"";
    NSString *reasonLower = [reason lowercaseString];
    if ([reasonLower containsString:@"memory"] || [reasonLower containsString:@"alloc"]) {
      reject(kOfflineOomCode, kOfflineSeparationOomMessage, nil);
      return;
    }
    reject(@"SEPARATION_FAILED",
           [NSString stringWithFormat:@"Separation failed: %@", reason],
           nil);
  }
  });
}

- (void)getSeparationSampleRate:(NSString *)instanceId
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
  SeparationLease lease = AcquireSeparationOrReject(SeparationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  resolve(@(lease->getSampleRate()));
}

- (void)getSeparationNumStems:(NSString *)instanceId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  SeparationLease lease = AcquireSeparationOrReject(SeparationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  resolve(@(lease->getNumStems()));
}

- (void)startSeparationOfflineLivePipeline:(NSString *)instanceId
                     audioInLiveBufferId:(NSString *)audioInLiveBufferId
                  audioOutLiveBufferIds:(NSArray<NSString *> *)audioOutLiveBufferIds
                                options:(JS::NativeSherpaOnnx::SpecStartSeparationOfflineLivePipelineOptions &)options
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
  // The codegen options struct only lives for the duration of this call, so
  // copy every field into an owned local before the block runs on another queue.
  NSString *attachedSegmentationEngineId = options.attachedSegmentationEngineId();
  NSString *segmentLiveBufferId = options.segmentLiveBufferId();

  SherpaOnnxRunPipelineStart(@"separation", @"SEPARATION_FAILED", reject, ^{
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run
  // of the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce
  // step) and the engine is released when it ended.
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  const std::string instanceIdStr = SeparationInstanceIdOf(instanceId);
  auto reservation = SeparationLivePipelines().reserve(instanceIdStr);
  SeparationLease engine = AcquireSeparationOrReject(instanceIdStr, reject);
  if (!engine) return;
  const int expectedStems = engine->getNumStems();

  std::string audioInId = (audioInLiveBufferId ? [audioInLiveBufferId UTF8String] : "");
  if (audioInId.find("live_") != 0) {
    reject(@"SEPARATION_BUFFER_KIND_MISMATCH",
           [NSString stringWithFormat:@"Expected live audio buffer (live_*) for audioIn, got: %@", audioInLiveBufferId],
           nil);
    return;
  }

  if (static_cast<NSInteger>(expectedStems) != (NSInteger)audioOutLiveBufferIds.count) {
    reject(@"SEPARATION_STEM_COUNT_MISMATCH",
           [NSString stringWithFormat:@"Expected %d output buffers, got %lu",
                                      expectedStems,
                                      (unsigned long)audioOutLiveBufferIds.count],
           nil);
    return;
  }

  // The shared start check takes at most StartLease::kMaxSpecs buffers: input audio, the segment
  // buffer and the stems.
  const int maxLiveStems = static_cast<int>(StartLease::kMaxSpecs) - 2;
  if (expectedStems > maxLiveStems) {
    reject(@"SEPARATION_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"too many output stems: %d (at most %d)", expectedStems, maxLiveStems],
           nil);
    return;
  }

  std::vector<std::string> audioOutIds;
  audioOutIds.reserve(audioOutLiveBufferIds.count);
  for (NSString *outId in audioOutLiveBufferIds) {
    if (outId == nil || [outId length] == 0) {
      reject(@"SEPARATION_BUFFER_NOT_FOUND", @"Output buffer id is empty", nil);
      return;
    }
    std::string outIdStr = [outId UTF8String];
    if (outIdStr.find("live_") != 0) {
      reject(@"SEPARATION_BUFFER_KIND_MISMATCH",
             [NSString stringWithFormat:@"Expected live audio buffer (live_*) for audioOut, got: %@", outId],
             nil);
      return;
    }
    audioOutIds.push_back(std::move(outIdStr));
  }

  if (attachedSegmentationEngineId.length == 0 || segmentLiveBufferId.length == 0) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"Missing attachedSegmentationEngineId or segmentLiveBufferId", nil);
    return;
  }

  std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
  std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];

  // Buffers, in one shared check (lookup, moved, kind, state, rate; no cursor: the worker reads
  // committed segments). In-roles first: audio in, segment in, then one audio out per stem; in
  // and outs record, every stem runs at the input's rate (the worker writes each segment at it).
  std::vector<BufSpec> specs;
  std::vector<std::string> ids;
  specs.push_back({sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording});
  ids.push_back(audioInId);
  specs.push_back({sobuf::BufKind::LiveSeg, sobuf::Role::In, sobuf::Need::Any});
  ids.push_back(segmentBufferIdStr);
  for (const auto &outIdStr : audioOutIds) {
    BufSpec stem{sobuf::BufKind::LiveAudio, sobuf::Role::Out, sobuf::Need::Recording};
    stem.rateOf = 0;
    specs.push_back(stem);
    ids.push_back(outIdStr);
  }
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kSeparation, specs.data(), ids.data(),
                                         specs.size(), &lease),
                       reject)) {
    return;
  }
  std::vector<std::shared_ptr<PaLiveEntry>> liveAudioOuts;
  liveAudioOuts.reserve(audioOutIds.size());
  for (size_t i = 0; i < audioOutIds.size(); ++i) {
    liveAudioOuts.push_back(lease.liveAudio(2 + i));
  }

  NSString *uuidString = [[NSUUID UUID] UUIDString];
  std::string pipelineId = "live_offline_sep_" + std::string([uuidString UTF8String]);

  if (!SeparationLivePipelines().replaceActive(instanceIdStr)) {
    // The old pipeline still runs after the wait: do not run a second one on the same engine.
    reject(@"SEPARATION_PIPELINE_ALREADY_RUNNING",
           [NSString stringWithFormat:@"Separation pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
           nil);
    return;
  }

  auto worker = std::make_shared<SeparationOfflineLivePipelineWorker>(
    pipelineId,
    attachedEngineIdStr,
    lease.liveAudio(0),
    segmentBufferIdStr,
    liveAudioOuts,
    std::move(engine)
  );

  // A start() that throws leaves no registered pipeline behind.
  so_register_and_start_streaming_pipeline(self, pipelineId, worker);
  if (!reservation.commit(pipelineId)) {
    // A destroy or re-init of the id ran since the start began and may have missed the worker.
    so_stop_pipeline_for_replace(pipelineId, worker);
    RejectSeparation(reject, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "separation", instanceIdStr));
    return;
  }

  resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] });
  });
}

- (void)destroySeparation:(NSString *)instanceId
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"separation", ^{
  // Deferred-free: the id is gone at once (a new use is SEPARATION_INSTANCE_NOT_FOUND), the live
  // pipeline stops, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is SEPARATION_INVALID_ARGUMENT.
  const std::string iid = SeparationInstanceIdOf(instanceId);
  const sherpaonnx::SoRegistryStatus status =
      g_separation_engines.remove(iid, [&] { SeparationLivePipelines().stopActive(iid); });
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    RejectSeparation(reject, sherpaonnx::SoRegistryError(status, "separation", iid));
    return;
  }
  resolve(nil);
    });
}

@end
