#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "OfflineAudioViewError.h"
#include "SoReject.h"
#include "SegmentRegistry.h"
#include "sherpa-onnx-diarization-wrapper.h"
#include "../core/DiarizationBridgeState.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

std::optional<std::string> OptionalUtf8String(NSString *value) {
  if (value == nil || [value length] == 0) {
    return std::nullopt;
  }
  return std::string([value UTF8String]);
}

float OptFloat(std::optional<double> value, float fallback) {
  if (!value.has_value()) return fallback;
  return static_cast<float>(value.value());
}

int32_t OptInt32(std::optional<double> value, int32_t fallback) {
  if (!value.has_value()) return fallback;
  return static_cast<int32_t>(value.value());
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  NSString *segmentationModel = options.segmentationModel();
  NSString *embeddingModel = options.embeddingModel();
  if (segmentationModel == nil || [segmentationModel length] == 0 ||
      embeddingModel == nil || [embeddingModel length] == 0) {
    reject(@"DIARIZATION_INIT_FAILED",
           @"segmentationModel and embeddingModel are required",
           nil);
    return;
  }

  const std::string instanceIdStr = [instanceId UTF8String];
  const float windowShiftRatio = OptFloat(options.windowShiftRatio(), 0.1f);
  const int32_t numClusters = OptInt32(options.numClusters(), -1);
  const float threshold = OptFloat(options.threshold(), 0.5f);
  bool computeConfidence = false;
  auto computeConfidenceOpt = options.computeConfidence();
  if (computeConfidenceOpt.has_value()) {
    computeConfidence = computeConfidenceOpt.value();
  }
  // Policy thresholds cross the bridge in ms; sherpa takes seconds.
  const float minDurationOn = OptFloat(options.minDurationOnMs(), 300.0f) / 1000.0f;
  const float minDurationOff = OptFloat(options.minDurationOffMs(), 500.0f) / 1000.0f;
  const float minActiveRatio = OptFloat(options.minActiveRatio(), 0.2f);
  const int32_t numThreads = std::max(1, OptInt32(options.numThreads(), 1));
  const auto provider = OptionalUtf8String(options.provider());
  bool debug = false;
  auto debugOpt = options.debug();
  if (debugOpt.has_value()) {
    debug = debugOpt.value();
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId), ^{
    @try {
      // The model load below takes seconds; g_diarization_mutex is held only for the map
      // update after it. The map entry is replaced so in-flight shared_ptrs keep the old wrapper.
      auto inst = std::make_shared<sherpaonnx::DiarizationWrapper>();

      sherpaonnx::DiarizationInitializeResult result = inst->initialize(
          std::string([segmentationModel UTF8String]),
          std::string([embeddingModel UTF8String]),
          windowShiftRatio,
          numClusters,
          threshold,
          computeConfidence,
          minDurationOn,
          minDurationOff,
          minActiveRatio,
          numThreads,
          provider,
          debug);

      std::shared_ptr<sherpaonnx::DiarizationWrapper> replaced;
      {
        std::lock_guard<std::mutex> lock(sherpaonnx::diarization::bridge::g_diarization_mutex);
        auto &instances = sherpaonnx::diarization::bridge::g_diarization_instances;
        auto it = instances.find(instanceIdStr);
        if (it != instances.end()) {
          replaced = std::move(it->second);
          instances.erase(it);
        }
        if (result.success) {
          instances[instanceIdStr] = std::move(inst);
        }
      }
      replaced.reset();

      if (!result.success) {
        NSString *errorMsg = result.error.empty()
            ? @"Failed to initialize diarization"
            : [NSString stringWithUTF8String:result.error.c_str()];
        NSString *errorCode = result.errorCode.empty()
            ? @"DIARIZATION_INIT_FAILED"
            : [NSString stringWithUTF8String:result.errorCode.c_str()];
        RCTLogWarn(@"[SherpaOnnxDiarization] initializeDiarization failed: %@", errorMsg);
        SherpaRejectInit(reject, errorCode, errorMsg, result.providerReport, @"DIARIZATION_PROVIDER_FAILED");
        return;
      }

      NSMutableDictionary *out = [@{
        @"success": @YES,
        @"sampleRate": @(result.sampleRate),
        @"executionProvider": SherpaExecutionProviderString(result.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(result.providerReport),
      } mutableCopy];
      if (!result.error.empty()) {
        out[@"error"] = [NSString stringWithUTF8String:result.error.c_str()];
      }
      if (!result.errorCode.empty()) {
        out[@"errorCode"] = [NSString stringWithUTF8String:result.errorCode.c_str()];
      }
      resolve(out);
    } @catch (NSException *exception) {
      reject(@"DIARIZATION_INIT_FAILED",
             [NSString stringWithFormat:@"Diarization init failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"DIARIZATION_INIT_FAILED",
             [NSString stringWithFormat:@"Diarization init failed: %@", @"unexpected native error"],
             nil);
    }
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }
  if (segmentsOutBufferId == nil || [segmentsOutBufferId length] == 0 ||
      ![segmentsOutBufferId hasPrefix:@"seg_off_"]) {
    reject(@"DIARIZATION_FAILED",
           [NSString stringWithFormat:
               @"Expected empty offline segment buffer (seg_off_*) for segmentsOut, got: %@",
               segmentsOutBufferId ?: @"(null)"],
           nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string audioInId = [audioInBufferId UTF8String];
  std::string segmentsOutId = [segmentsOutBufferId UTF8String];
  if (audioInId.find("off_") != 0) {
    reject(@"DIARIZATION_FAILED",
           [NSString stringWithFormat:@"Expected offline audio buffer (off_*) for audioIn, got: %@",
                                      audioInBufferId],
           nil);
    return;
  }

  int inSampleRate = 0;
  int inNumSamples = 0;
  std::string errCode;
  std::string errMsg;
  if (!pa_get_offline_metadata(audioInId, &inSampleRate, &inNumSamples, &errCode, &errMsg)) {
    reject(@"DIARIZATION_BUFFER_NOT_FOUND",
           [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioInBufferId],
           nil);
    return;
  }
  if (inSampleRate <= 0 || inNumSamples <= 0) {
    reject(@"DIARIZATION_FAILED",
           [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioInBufferId],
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
    if (!it->second->segments.empty()) {
      reject(@"DIARIZATION_FAILED",
             @"segmentOut must be an empty offline segment buffer",
             nil);
      return;
    }
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId), ^{
    @try {
      PaOfflineSampleView pcmView;
      std::string pcmErrCode;
      std::string pcmErrMsg;
      if (!pa_acquire_offline_sample_view(audioInId, -1, -1, &pcmView, &pcmErrCode, &pcmErrMsg)) {
        // Missing: DIARIZATION_BUFFER_NOT_FOUND; a file changed in place keeps its audio code.
        SoRejectIfFailed(so_offline_audio_view_error("DIARIZATION_BUFFER_NOT_FOUND", audioInId,
                                                     pcmErrCode, pcmErrMsg),
                         reject);
        return;
      }
      if (pcmView.count == 0 || pcmView.data == nullptr) {
        reject(@"DIARIZATION_FAILED",
               [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioInBufferId],
               nil);
        return;
      }

      auto wrapper =
          sherpaonnx::diarization::bridge::LookupDiarization(instanceIdStr);
      if (!wrapper) {
        reject(@"DIARIZATION_NOT_INITIALIZED",
               [NSString stringWithFormat:@"Diarization instance not found: %@", instanceId],
               nil);
        return;
      }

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
          result.sampleRate > 0 ? result.sampleRate : inSampleRate;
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId), ^{
    @try {
      auto wrapper =
          sherpaonnx::diarization::bridge::LookupDiarization(instanceIdStr);
      if (!wrapper) {
        reject(@"DIARIZATION_NOT_INITIALIZED",
               [NSString stringWithFormat:@"Diarization instance not found: %@", instanceId],
               nil);
        return;
      }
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"DIARIZATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId), ^{
    @try {
      auto wrapper =
          sherpaonnx::diarization::bridge::LookupDiarization(instanceIdStr);
      if (!wrapper) {
        reject(@"DIARIZATION_NOT_INITIALIZED",
               [NSString stringWithFormat:@"Diarization instance not found: %@", instanceId],
               nil);
        return;
      }
      std::vector<sherpaonnx::DiarizationClusterEmbeddingDto> embeddings =
          wrapper->getClusterEmbeddings();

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
  if (instanceId == nil || [instanceId length] == 0) {
    resolve(nil);
    return;
  }
  const std::string instanceIdStr = [instanceId UTF8String];
  @try {
    auto wrapper =
        sherpaonnx::diarization::bridge::LookupDiarization(instanceIdStr);
    if (wrapper) {
      wrapper->cancel();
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
  if (instanceId == nil || [instanceId length] == 0) {
    resolve(nil);
    return;
  }
  const std::string instanceIdStr = [instanceId UTF8String];
  dispatch_async(SherpaOnnxInstanceQueue(@"diarization", instanceId), ^{
    @try {
      std::shared_ptr<sherpaonnx::DiarizationWrapper> doomed;
      {
        std::lock_guard<std::mutex> lock(sherpaonnx::diarization::bridge::g_diarization_mutex);
        auto it = sherpaonnx::diarization::bridge::g_diarization_instances.find(instanceIdStr);
        if (it != sherpaonnx::diarization::bridge::g_diarization_instances.end()) {
          if (it->second) {
            it->second->cancel();
          }
          doomed = std::move(it->second);
          sherpaonnx::diarization::bridge::g_diarization_instances.erase(it);
        }
      }
      // Destructor releases when last shared_ptr drops (after in-flight process).
      resolve(nil);
    } @catch (NSException *exception) {
      reject(@"DIARIZATION_DESTROY_FAILED",
             [NSString stringWithFormat:@"destroyDiarization failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"DIARIZATION_DESTROY_FAILED",
             [NSString stringWithFormat:@"destroyDiarization failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

@end
