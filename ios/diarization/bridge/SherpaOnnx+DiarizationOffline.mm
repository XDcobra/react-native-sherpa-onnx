#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "OfflineRunCodes.h"
#include "SoReject.h"
#include "SegmentRegistry.h"
#include "sherpa-onnx-diarization-offline-init.h"
#include "sherpa-onnx-diarization-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"
#include "../core/DiarizationBridgeState.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

namespace {

using DiarizationLease = sherpaonnx::SoEngineLease<sherpaonnx::DiarizationWrapper>;

/** Rejects with the code of `error` (the diarization code row of the shared C++). */
void RejectDiarization(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kDiarizationCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

/** The lease of `iid`, or none after rejecting DIARIZATION_INVALID_ARGUMENT / DIARIZATION_INSTANCE_NOT_FOUND. */
DiarizationLease AcquireDiarizationOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  DiarizationLease lease = DiarizationOfflineEngines().acquire(iid, &status);
  if (!lease) RejectDiarization(reject, sherpaonnx::SoRegistryError(status, "diarization", iid));
  return lease;
}

NSDictionary *ProcessResultToDict(const sherpaonnx::DiarizationProcessResult &result) {
  NSMutableArray *segments = [NSMutableArray arrayWithCapacity:result.segments.size()];
  for (const auto &seg : result.segments) {
    NSMutableDictionary *segDict = [@{
      @"start": @(seg.start),
      @"end": @(seg.end),
      @"speaker": @(seg.speaker),
    } mutableCopy];
    if (seg.confidence > -1.5f) {
      segDict[@"confidence"] = @(seg.confidence);
    }
    [segments addObject:segDict];
  }

  NSMutableDictionary *out = [@{
    @"success": @(result.success),
    @"segments": segments,
    @"numSpeakers": @(result.numSpeakers),
    @"sampleRate": @(result.sampleRate),
  } mutableCopy];

  if (!result.error.empty()) {
    out[@"error"] = [NSString stringWithUTF8String:result.error.c_str()];
  }
  if (!result.errorCode.empty()) {
    out[@"errorCode"] = [NSString stringWithUTF8String:result.errorCode.c_str()];
  }
  if (!result.speakersPerFrame.empty()) {
    NSMutableArray *spf = [NSMutableArray arrayWithCapacity:result.speakersPerFrame.size()];
    for (int32_t v : result.speakersPerFrame) {
      [spf addObject:@(v)];
    }
    out[@"speakersPerFrame"] = spf;
  }
  return out;
}

/** Product diarize path: segments already written to segmentsOut; omit timeline array. */
NSDictionary *ProcessResultToDictWritten(
    const sherpaonnx::DiarizationProcessResult &result,
    NSUInteger segmentCount,
    int sampleRate) {
  NSMutableDictionary *out = [@{
    @"success": @(result.success),
    @"segments": @[],
    @"segmentCount": @(segmentCount),
    @"numSpeakers": @(result.numSpeakers),
    @"sampleRate": @(sampleRate),
  } mutableCopy];

  if (!result.error.empty()) {
    out[@"error"] = [NSString stringWithUTF8String:result.error.c_str()];
  }
  if (!result.errorCode.empty()) {
    out[@"errorCode"] = [NSString stringWithUTF8String:result.errorCode.c_str()];
  }
  if (!result.speakersPerFrame.empty()) {
    NSMutableArray *spf = [NSMutableArray arrayWithCapacity:result.speakersPerFrame.size()];
    for (int32_t v : result.speakersPerFrame) {
      [spf addObject:@(v)];
    }
    out[@"speakersPerFrame"] = spf;
  }
  return out;
}

}  // namespace

@implementation SherpaOnnx (DiarizationOffline)

- (void)initializeDiarization:(NSString *)instanceId
                      options:(JS::NativeSherpaOnnx::DiarizationInitBridgeOptions &)options
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const std::string iid = DiarizationInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kDiarizationCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // an owned typed map here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the rows of diarization/sherpa-onnx-diarization-offline-init.h,
  // guarded by jest against the codegen spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  const auto putString = [&](const char *key, NSString *value) {
    if (value != nil) optionMap[key] = sherpaonnx::OptionValue::String([value UTF8String]);
  };
  const auto putNumber = [&](const char *key, std::optional<double> value) {
    if (value.has_value()) optionMap[key] = sherpaonnx::OptionValue::Number(*value);
  };
  putString("segmentationModel", options.segmentationModel());
  putString("embeddingModel", options.embeddingModel());
  putNumber("windowShiftRatio", options.windowShiftRatio());
  putNumber("numClusters", options.numClusters());
  putNumber("threshold", options.threshold());
  if (const auto computeConfidence = options.computeConfidence(); computeConfidence.has_value()) {
    optionMap["computeConfidence"] = sherpaonnx::OptionValue::Bool(*computeConfidence);
  }
  putNumber("minDurationOnMs", options.minDurationOnMs());
  putNumber("minDurationOffMs", options.minDurationOffMs());
  putNumber("minActiveRatio", options.minActiveRatio());
  putNumber("numThreads", options.numThreads());
  putString("provider", options.provider());
  if (const auto debug = options.debug(); debug.has_value()) {
    optionMap["debug"] = sherpaonnx::OptionValue::Bool(*debug);
  }

  SherpaOnnxRunModelLifecycle(@"diarization", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::DiarizationEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveDiarizationInit(optionMap, &config);
  sherpaonnx::DiarizationInitializeResult load;
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = DiarizationOfflineEngines().reinit(
        iid,
        [&](sherpaonnx::DiarizationWrapper &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [] {});
    error = sherpaonnx::SoRegistryError(status, "diarization", iid, sherpaonnx::DiarizationLoadError(load));
  }
  if (error.failed()) {
    RCTLogWarn(@"[SherpaOnnxDiarization] initializeDiarization failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kDiarizationCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  resolve(@{
    @"success": @YES,
    @"sampleRate": @(load.sampleRate),
    @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
    @"providerAttempts": SherpaProviderAttempts(load.providerReport),
  });
  });
}

- (void)diarizeOffline:(NSString *)instanceId
       audioInBufferId:(NSString *)audioInBufferId
  segmentsOutBufferId:(NSString *)segmentsOutBufferId
        includeOverlap:(NSNumber *)includeOverlap
           operationId:(NSString * _Nullable)operationId
               resolve:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject
{
  // Optional spec parameter: codegen passes NSNumber* (nil when omitted).
  const bool includeOverlapValue = includeOverlap != nil && includeOverlap.boolValue;
  // The instance first (blank id, no usable engine: coded), then the arguments. Leased here, on
  // the module queue, in call order: a re-init that follows waits for the run (or answers busy), a
  // destroy resolves at once and the engine is released when the run ends.
  const std::string instanceIdStr = DiarizationInstanceIdOf(instanceId);
  DiarizationLease lease = AcquireDiarizationOrReject(instanceIdStr, reject);
  if (!lease) return;
  auto engine = std::make_shared<DiarizationLease>(std::move(lease));
  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }
  if (segmentsOutBufferId == nil || [segmentsOutBufferId length] == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"segmentsOutBufferId is required", nil);
    return;
  }

  std::string audioInId = [audioInBufferId UTF8String];
  std::string segmentsOutId = [segmentsOutBufferId UTF8String];
  // The one order of the offline runs (common/OfflineRunCodes.h): the audio input (kind,
  // existence, not empty), then the segment output.
  {
    PaOfflineSampleView inputCheck;
    if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kDiarization, audioInId, -1, -1,
                                                  &inputCheck),
                         reject)) {
      return;
    }
  }
  if (![segmentsOutBufferId hasPrefix:@"seg_off_"]) {
    reject(@"DIARIZATION_BUFFER_KIND_MISMATCH",
           [NSString stringWithFormat:@"Expected an offline segment buffer (seg_off_*) for segmentsOut, got: %@",
                                      segmentsOutBufferId],
           nil);
    return;
  }

  {
    std::lock_guard<std::mutex> lock(g_seg_mutex);
    auto it = g_seg_offline.find(segmentsOutId);
    if (it == g_seg_offline.end() || !it->second) {
      reject(@"DIARIZATION_BUFFER_NOT_FOUND",
             [NSString stringWithFormat:@"Offline segment buffer not found: %@",
                                        segmentsOutBufferId],
             nil);
      return;
    }
  }
  // The segment output is still empty (shared preflight, SEGMENT_INVALID_STATE otherwise), taken
  // outside the registry lock.
  if (SoRejectIfFailed(so_check_offline_segment_out(so_offline_run::kDiarization, segmentsOutId), reject)) {
    return;
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId), ^{
    @try {
      PaOfflineSampleView pcmView;
      if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kDiarization, audioInId, -1, -1,
                                                    &pcmView),
                           reject)) {
        return;
      }

      DiarizationLease &wrapper = *engine;

      // With an operationId, forward the core's (throttled) progress as
      // `diarizationProgress` events; JS matches them by operationId.
      sherpaonnx::DiarizationProgressFn onProgress;
      NSString *progressOpId =
          (operationId != nil && [operationId length] > 0) ? [operationId copy] : nil;
      if (progressOpId != nil) {
        __weak SherpaOnnx *weakSelf = self;
        NSString *progressInstanceId = [instanceId copy];
        onProgress = [weakSelf, progressOpId, progressInstanceId](
                         const sherpaonnx::DiarizationProgressDto &p) {
          NSDictionary *body = @{
            @"operationId": progressOpId,
            @"instanceId": progressInstanceId,
            @"fraction": @(std::max(0.f, std::min(1.f, p.fraction))),
            @"phase": [NSString stringWithUTF8String:p.phase.c_str()] ?: @"",
            @"current": @(p.current),
            @"total": @(p.total),
          };
          dispatch_async(dispatch_get_main_queue(), ^{
            SherpaOnnx *emitter = weakSelf;
            if (!emitter) {
              return;
            }
            [emitter sendEventWithName:@"diarizationProgress" body:body];
          });
        };
      }
      sherpaonnx::DiarizationProcessResult result =
          wrapper->processMonoSamples(pcmView.data, static_cast<int32_t>(pcmView.count),
                                       pcmView.sampleRate, includeOverlapValue,
                                       onProgress);
      if (!result.success) {
        SherpaRejectRun(reject, @"DIARIZATION_FAILED", result.errorCode,
               result.error.empty()
                   ? @"Diarization process failed"
                   : [NSString stringWithUTF8String:result.error.c_str()],
                        wrapper->executionProvider());
        return;
      }

      const int sampleRate =
          result.sampleRate > 0 ? result.sampleRate : pcmView.sampleRate;
      std::vector<SegRecord> records;
      records.reserve(result.segments.size());
      for (const auto &seg : result.segments) {
        const int startSample =
            std::max(0, static_cast<int>(std::lround(seg.start * sampleRate)));
        const int endSample =
            std::max(startSample, static_cast<int>(std::lround(seg.end * sampleRate)));
        const int64_t durationUs =
            seg_frames_to_us(static_cast<int64_t>(endSample) - startSample, sampleRate);
        SegRecord r;
        r.id = "seg_off_" + std::to_string(startSample) + "_" + std::to_string(endSample);
        r.kind = "diarization";
        r.sourceAudioBufferId = audioInId;
        r.startSample = startSample;
        r.endSample = endSample;
        r.sampleRate = sampleRate;
        r.durationUs = durationUs;
        if (seg.confidence > -1.5f) {
          r.hasConfidence = true;
          r.confidence = seg.confidence;
        } else {
          r.hasConfidence = false;
        }
        r.payloadJson =
            std::string("{\"source\":\"diarization\",\"speaker\":") +
            std::to_string(seg.speaker) + "}";
        records.push_back(std::move(r));
      }

      {
        std::lock_guard<std::mutex> lock(g_seg_mutex);
        auto it = g_seg_offline.find(segmentsOutId);
        if (it == g_seg_offline.end() || !it->second) {
          reject(@"DIARIZATION_BUFFER_NOT_FOUND",
                 [NSString stringWithFormat:@"Offline segment buffer not found: %@",
                                            segmentsOutBufferId],
                 nil);
          return;
        }
        if (!it->second->segments.empty()) {
          reject(@"DIARIZATION_FAILED",
                 @"segmentOut must be an empty offline segment buffer",
                 nil);
          return;
        }
        it->second->segments = std::move(records);
      }

      resolve(ProcessResultToDictWritten(result, result.segments.size(), sampleRate));
    } @catch (NSException *exception) {
      reject(@"DIARIZATION_FAILED",
             [NSString stringWithFormat:@"Diarization process failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"DIARIZATION_FAILED",
             [NSString stringWithFormat:@"Diarization process failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

- (void)reclusterDiarization:(NSString *)instanceId
                 numClusters:(double)numClusters
                   threshold:(double)threshold
           computeConfidence:(BOOL)computeConfidence
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded), leased on the module queue in call order.
  DiarizationLease lease = AcquireDiarizationOrReject(DiarizationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  auto engine = std::make_shared<DiarizationLease>(std::move(lease));

  dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId), ^{
    @try {
      DiarizationLease &wrapper = *engine;
      sherpaonnx::DiarizationProcessResult result =
          wrapper->recluster(static_cast<int32_t>(numClusters),
                             static_cast<float>(threshold),
                             computeConfidence ? true : false);
      if (!result.success) {
        SherpaRejectRun(reject, @"DIARIZATION_FAILED", result.errorCode,
               result.error.empty()
                   ? @"Diarization recluster failed"
                   : [NSString stringWithUTF8String:result.error.c_str()],
                        wrapper->executionProvider());
        return;
      }
      resolve(ProcessResultToDict(result));
    } @catch (NSException *exception) {
      reject(@"DIARIZATION_FAILED",
             [NSString stringWithFormat:@"Diarization recluster failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"DIARIZATION_FAILED",
             [NSString stringWithFormat:@"Diarization recluster failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

- (void)getDiarizationClusterEmbeddings:(NSString *)instanceId
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
  DiarizationLease lease = AcquireDiarizationOrReject(DiarizationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  auto engine = std::make_shared<DiarizationLease>(std::move(lease));

  dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId), ^{
    @try {
      std::vector<sherpaonnx::DiarizationClusterEmbeddingDto> embeddings =
          (*engine)->getClusterEmbeddings();

      NSMutableArray *out = [NSMutableArray arrayWithCapacity:embeddings.size()];
      for (const auto &entry : embeddings) {
        NSMutableArray *emb = [NSMutableArray arrayWithCapacity:entry.embedding.size()];
        for (float v : entry.embedding) {
          [emb addObject:@(v)];
        }
        [out addObject:@{
          @"speaker": @(entry.speaker),
          @"embedding": emb,
        }];
      }
      resolve(out);
    } @catch (NSException *exception) {
      reject(@"DIARIZATION_FAILED",
             [NSString stringWithFormat:@"getDiarizationClusterEmbeddings failed: %@",
                                        exception.reason],
             nil);
    } @catch (...) {
      reject(@"DIARIZATION_FAILED",
             [NSString stringWithFormat:@"getDiarizationClusterEmbeddings failed: %@",
                                        @"unexpected native error"],
             nil);
    }
  });
}

- (void)cancelDiarization:(NSString *)instanceId
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
  // A no-op for an id without a usable engine: nothing runs.
  const std::string iid = DiarizationInstanceIdOf(instanceId);
  if (iid.empty()) {
    resolve(nil);
    return;
  }
  @try {
    sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
    if (DiarizationLease lease = DiarizationOfflineEngines().acquire(iid, &status)) {
      lease->cancel();
    }
    resolve(nil);
  } @catch (NSException *exception) {
    reject(@"DIARIZATION_FAILED",
           [NSString stringWithFormat:@"cancelDiarization failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"DIARIZATION_FAILED",
           [NSString stringWithFormat:@"cancelDiarization failed: %@", @"unexpected native error"],
           nil);
  }
}

- (void)destroyDiarization:(NSString *)instanceId
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunModelLifecycle(@"diarization", ^{
  // Deferred-free: the id is gone at once (a new use is DIARIZATION_INSTANCE_NOT_FOUND), a run in
  // flight is cancelled, and the engine is released when its last running use ends. Never waits,
  // never busy; an unknown id resolves, a blank id is DIARIZATION_INVALID_ARGUMENT.
  const std::string iid = DiarizationInstanceIdOf(instanceId);
  if (!iid.empty()) {
    sherpaonnx::SoRegistryStatus leaseStatus = sherpaonnx::SoRegistryStatus::kOk;
    if (DiarizationLease lease = DiarizationOfflineEngines().acquire(iid, &leaseStatus)) {
      lease->cancel();
    }
  }
  const sherpaonnx::SoRegistryStatus status = DiarizationOfflineEngines().remove(iid, [] {});
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    RejectDiarization(reject, sherpaonnx::SoRegistryError(status, "diarization", iid));
    return;
  }
  resolve(nil);
  });
}

@end
