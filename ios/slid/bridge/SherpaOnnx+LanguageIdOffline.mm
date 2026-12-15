#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#include "SoLifecycleGuard.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "OfflineRunCodes.h"
#include "SoReject.h"
#include "SegmentRegistry.h"
#include "sherpa-onnx-language-id-init.h"
#include "sherpa-onnx-slid-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../core/LanguageIdBridgeState.h"

#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "init/SoGuardedReinit.h"
#include "SoObjC.h"

namespace {

using LanguageIdLease = sherpaonnx::SoEngineLease<sherpaonnx::SpokenLanguageIdWrapper>;

/** The lease of `iid`, or none after rejecting LANGUAGE_ID_INVALID_ARGUMENT / LANGUAGE_ID_INSTANCE_NOT_FOUND. */
LanguageIdLease AcquireLanguageIdOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  LanguageIdLease lease = SlidEngines().acquire(iid, &status);
  if (!lease) SoRejectInitError(reject, sherpaonnx::kLanguageIdCodes, sherpaonnx::SoRegistryError(status, "language identification", iid));
  return lease;
}

}  // namespace

@implementation SherpaOnnx (LanguageIdOffline)

- (void)initializeLanguageId:(NSString *)instanceId
                     options:(JS::NativeSherpaOnnx::LanguageIdInitBridgeOptions &)options
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const SoLifecycleGuard guard{reject, sherpaonnx::kLanguageIdCodes, SoLifecycleGuard::Init};
  try {
  const std::string iid = InstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kLanguageIdCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of slid/sherpa-onnx-language-id-init.h,
  // guarded by jest against the codegen spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  SoPut(optionMap, "initMode", options.initMode());
  SoPut(optionMap, "modelDir", options.modelDir());
  SoPut(optionMap, "modelType", options.modelType());
  SoPut(optionMap, "quantization", options.quantization());
  SoPut(optionMap, "tailPaddings", options.tailPaddings());
  SoPut(optionMap, "numThreads", options.numThreads());
  SoPut(optionMap, "provider", options.provider());
  SoPut(optionMap, "debug", options.debug());
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  if (!SoModelPathsFromObject(options.modelPaths(), &pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kLanguageIdCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            pathError, "");
    return;
  }

  guard.enqueue(@"languageId", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::LanguageIdEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveLanguageIdInit(optionMap, pathMap, &config);
  sherpaonnx::SlidInitializeResult load;
  if (!error.failed()) {
    error = sherpaonnx::SoReinitGuarded(
        SlidEngines(), "language identification", iid,
        [&](sherpaonnx::SpokenLanguageIdWrapper &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { SlidLivePipelines().stopActive(iid); }, [&] { return sherpaonnx::LanguageIdLoadError(load); });
  }
  if (error.failed()) {
    RCTLogWarn(@"[SherpaOnnxLanguageId] initializeLanguageId failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kLanguageIdCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  resolve(@{
    @"success": @YES,
    @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
    @"providerAttempts": SherpaProviderAttempts(load.providerReport),
  });
  });
  } catch (...) {
    guard.rejectException();
  }
}

- (void)identifyLanguageOffline:(NSString *)instanceId
                  audioBufferId:(NSString *)audioBufferId
                    startSample:(NSNumber *)startSample
                      endSample:(NSNumber *)endSample
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded), then the arguments. Leased here, on
  // the module queue, in call order: a re-init that follows waits for the run (or answers busy), a
  // destroy resolves at once and the engine is released when the run ends.
  const std::string instanceIdStr = InstanceIdOf(instanceId);
  LanguageIdLease lease = AcquireLanguageIdOrReject(instanceIdStr, reject);
  if (!lease) return;
  auto engine = std::make_shared<LanguageIdLease>(std::move(lease));
  if (audioBufferId == nil || [audioBufferId length] == 0) {
    reject(@"LANGUAGE_ID_BUFFER_NOT_FOUND", @"audioBufferId is required", nil);
    return;
  }

  const bool hasStart = startSample != nil;
  const bool hasEnd = endSample != nil;
  if (hasStart != hasEnd) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
           @"startSample and endSample must both be provided or both omitted",
           nil);
    return;
  }

  const std::string audioInId = [audioBufferId UTF8String];

  // One shared preflight (kind, existence, not empty), the same on both platforms.
  PaOfflineSampleView wholeView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kLanguageId, audioInId, -1, -1,
                                                &wholeView),
                       reject)) {
    return;
  }
  wholeView = PaOfflineSampleView{};

  // The range as the caller gave it: native clamps it once (so_clamp_sample_range).
  SoSampleRange range;
  range.has = hasStart;
  if (hasStart) {
    range.start = [startSample doubleValue];
    range.end = [endSample doubleValue];
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"languageId", instanceId), ^{
    @try {
      PaOfflineSampleView pcmView;
      bool rangeEmpty = false;
      if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kLanguageId, audioInId, range,
                                                    &pcmView, &rangeEmpty),
                           reject)) {
        return;
      }
      if (rangeEmpty) {
        resolve(@{
          @"lang": @"",
          @"audioDurationUs": @(0.0),
          @"elapsedMs": @(0.0),
        });
        return;
      }
      const int sampleRate = pcmView.sampleRate;

      const auto t0 = std::chrono::steady_clock::now();
      const int64_t audioDurationUs =
          seg_frames_to_us(static_cast<int64_t>(pcmView.count), sampleRate);

      const auto computed = (*engine)->compute(
          pcmView.data, static_cast<int32_t>(pcmView.count), sampleRate);
      if (!computed.success) {
        NSString *msg = computed.error.empty()
            ? @"Language identification compute failed"
            : [NSString stringWithUTF8String:computed.error.c_str()];
        SherpaRejectRun(reject,
                        computed.outOfMemory ? @"LANGUAGE_ID_OUT_OF_MEMORY" : @"LANGUAGE_ID_IDENTIFY_FAILED",
                        computed.errorCode, msg, (*engine)->executionProvider());
        return;
      }

      NSString *langStr = [NSString stringWithUTF8String:computed.lang.c_str()];

      const auto t1 = std::chrono::steady_clock::now();
      const double elapsedMs =
          std::chrono::duration<double, std::milli>(t1 - t0).count();

      resolve(@{
        @"lang": langStr ?: @"",
        @"audioDurationUs": @((double)audioDurationUs),
        @"elapsedMs": @(elapsedMs),
      });
    } @catch (NSException *exception) {
      reject(@"LANGUAGE_ID_IDENTIFY_FAILED",
             [NSString stringWithFormat:@"Language identification failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"LANGUAGE_ID_IDENTIFY_FAILED",
             [NSString stringWithFormat:@"Language identification failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

- (void)destroyLanguageId:(NSString *)instanceId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
  const SoLifecycleGuard guard{reject, sherpaonnx::kLanguageIdCodes, SoLifecycleGuard::Destroy};
  try {
  guard.enqueue(@"languageId", ^{
  // Deferred-free: the id is gone at once (a new use is LANGUAGE_ID_INSTANCE_NOT_FOUND), the live
  // pipeline stops, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is LANGUAGE_ID_INVALID_ARGUMENT.
  const std::string iid = InstanceIdOf(instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  if (!SoRemoveOrReject(reject, sherpaonnx::kLanguageIdCodes, SlidEngines(), iid,
                        [&] { SlidLivePipelines().stopActive(iid); }, &status)) {
    return;
  }
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    SoRejectInitError(reject, sherpaonnx::kLanguageIdCodes, sherpaonnx::SoRegistryError(status, "language identification", iid));
    return;
  }
  resolve(nil);
  });
  } catch (...) {
    guard.rejectException();
  }
}

- (void)labelLanguageIdOfflineSegments:(NSString *)instanceId
                             audioInId:(NSString *)audioInId
                          segmentsInId:(NSString *)segmentsInId
                         segmentsOutId:(NSString *)segmentsOutId
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded), then the arguments (leased here, on the
  // module queue, in call order; see identifyLanguageOffline).
  const std::string instanceIdStr = InstanceIdOf(instanceId);
  LanguageIdLease lease = AcquireLanguageIdOrReject(instanceIdStr, reject);
  if (!lease) return;
  auto engine = std::make_shared<LanguageIdLease>(std::move(lease));
  if (audioInId == nil || [audioInId length] == 0) {
    reject(@"LANGUAGE_ID_BUFFER_NOT_FOUND", @"audioInId is required", nil);
    return;
  }
  if (segmentsInId == nil || [segmentsInId length] == 0) {
    reject(@"LANGUAGE_ID_BUFFER_NOT_FOUND", @"segmentsInId is required", nil);
    return;
  }
  if (segmentsOutId == nil || [segmentsOutId length] == 0) {
    reject(@"LANGUAGE_ID_BUFFER_NOT_FOUND", @"segmentsOutId is required", nil);
    return;
  }

  const std::string audioInIdStr = [audioInId UTF8String];
  const std::string segmentsInIdStr = [segmentsInId UTF8String];
  const std::string segmentsOutIdStr = [segmentsOutId UTF8String];

  if (segmentsInIdStr.find("seg_off_") != 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*) for segmentsIn, got: %@", segmentsInId],
           nil);
    return;
  }
  if (segmentsOutIdStr.find("seg_off_") != 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*) for segmentsOut, got: %@", segmentsOutId],
           nil);
    return;
  }

  // One shared preflight (kind, existence, not empty), the same on both platforms.
  PaOfflineSampleView wholeView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kLanguageId, audioInIdStr, -1, -1,
                                                &wholeView),
                       reject)) {
    return;
  }
  const int inSampleRate = wholeView.sampleRate;
  const int inNumSamples = static_cast<int>(wholeView.count);
  wholeView = PaOfflineSampleView{};

  std::vector<SegRecord> inputSegments;
  {
    std::lock_guard<std::mutex> lock(g_seg_mutex);
    auto itIn = g_seg_offline.find(segmentsInIdStr);
    if (itIn == g_seg_offline.end() || !itIn->second) {
      reject(@"LANGUAGE_ID_BUFFER_NOT_FOUND",
             [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsInId],
             nil);
      return;
    }
    inputSegments = itIn->second->segments;

    auto itOut = g_seg_offline.find(segmentsOutIdStr);
    if (itOut == g_seg_offline.end() || !itOut->second) {
      reject(@"LANGUAGE_ID_BUFFER_NOT_FOUND",
             [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsOutId],
             nil);
      return;
    }
  }
  // The segment output is still empty (shared preflight, SEGMENT_INVALID_STATE otherwise), taken
  // outside the registry lock.
  if (SoRejectIfFailed(so_check_offline_segment_out(so_offline_run::kLanguageId, segmentsOutIdStr), reject)) {
    return;
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"languageId", instanceId), ^{
    @try {
      std::vector<SegRecord> speechSpans;
      speechSpans.reserve(inputSegments.size());
      for (const auto &seg : inputSegments) {
        if (seg.kind == "speech" && seg.endSample > seg.startSample) {
          speechSpans.push_back(seg);
        }
      }

      if (speechSpans.empty()) {
        {
          std::lock_guard<std::mutex> lock(g_seg_mutex);
          auto itOut = g_seg_offline.find(segmentsOutIdStr);
          if (itOut != g_seg_offline.end() && itOut->second) {
            itOut->second->segments.clear();
          }
        }
        resolve(@{
          @"labeledCount": @0,
          @"dominantLanguage": @"",
          @"distribution": @{},
          @"switches": @[],
          @"segments": @[],
        });
        return;
      }

      std::vector<SegRecord> records;
      records.reserve(speechSpans.size());
      NSMutableArray *segmentsArray = [NSMutableArray arrayWithCapacity:speechSpans.size()];
      NSMutableArray *switchesArray = [NSMutableArray array];
      std::unordered_map<std::string, double> durationByLang;
      double totalSpeechDurationUs = 0.0;
      NSString *previousLang = nil;

      for (size_t i = 0; i < speechSpans.size(); ++i) {
        const auto &span = speechSpans[i];
        // The shared clamp (so_clamp_sample_range), the same as Android.
        SoSampleRange spanRange;
        spanRange.has = true;
        spanRange.start = span.startSample;
        spanRange.end = span.endSample;
        int start = 0;
        int end = 0;
        const bool hasFrames = so_clamp_sample_range(spanRange, inNumSamples, &start, &end);

        PaOfflineSampleView pcmView;
        std::string sliceErrCode;
        std::string sliceErrMsg;
        bool havePcm = false;
        if (hasFrames) {
          if (!pa_acquire_offline_sample_view(audioInIdStr, start, end, &pcmView, &sliceErrCode,
                                              &sliceErrMsg)) {
            SoRejectIfFailed(so_offline_audio_view_error("LANGUAGE_ID_BUFFER_NOT_FOUND",
                                                         audioInIdStr, sliceErrCode, sliceErrMsg),
                             reject);
            return;
          }
          havePcm = pcmView.count > 0 && pcmView.data != nullptr;
        }

        NSString *langStr = @"";
        if (havePcm) {
          const auto computed = (*engine)->compute(
              pcmView.data, static_cast<int32_t>(pcmView.count), inSampleRate);
          if (!computed.success && computed.outOfMemory) {
            // A failed allocation is not an unlabeled segment: reject the whole run.
            reject(@"LANGUAGE_ID_OUT_OF_MEMORY",
                   [NSString stringWithUTF8String:computed.error.c_str()], nil);
            return;
          }
          if (computed.success && !computed.lang.empty()) {
            langStr = [NSString stringWithUTF8String:computed.lang.c_str()];
          }
        }

        const int64_t durationUs = span.durationUs > 0
            ? span.durationUs
            : seg_frames_to_us(static_cast<int64_t>(span.endSample) - span.startSample, inSampleRate);
        const int64_t startUs = seg_frames_to_us(span.startSample, inSampleRate);
        const int64_t endUs = seg_frames_to_us(span.endSample, inSampleRate);

        SegRecord r = span;
        r.payloadJson = std::string("{\"source\":\"languageId\",\"lang\":\"") + [langStr UTF8String] + "\"}";
        records.push_back(std::move(r));

        [segmentsArray addObject:@{
          @"segmentIndex": @(i),
          @"startUs": @((double)startUs),
          @"endUs": @((double)endUs),
          @"durationUs": @((double)durationUs),
          @"lang": langStr,
        }];

        if ([langStr length] > 0) {
          std::string lStr = [langStr UTF8String];
          durationByLang[lStr] += static_cast<double>(durationUs);
          totalSpeechDurationUs += static_cast<double>(durationUs);

          if (previousLang == nil || ![langStr isEqualToString:previousLang]) {
            [switchesArray addObject:@{
              @"atUs": @((double)startUs),
              @"from": previousLang ?: [NSNull null],
              @"to": langStr,
              @"segmentIndex": @(i),
            }];
            previousLang = langStr;
          }
        }
      }

      {
        std::lock_guard<std::mutex> lock(g_seg_mutex);
        auto itOut = g_seg_offline.find(segmentsOutIdStr);
        if (itOut == g_seg_offline.end() || !itOut->second) {
          reject(@"LANGUAGE_ID_BUFFER_NOT_FOUND",
                 [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsOutId],
                 nil);
          return;
        }
        itOut->second->segments = std::move(records);
      }

      std::string dominantLanguage = "";
      double maxDuration = -1.0;
      NSMutableDictionary *distDict = [NSMutableDictionary dictionary];
      if (totalSpeechDurationUs > 0.0) {
        for (const auto &pair : durationByLang) {
          if (pair.second > maxDuration) {
            maxDuration = pair.second;
            dominantLanguage = pair.first;
          }
          const double fraction = std::round((pair.second / totalSpeechDurationUs) * 10000.0) / 10000.0;
          [distDict setObject:@(fraction) forKey:[NSString stringWithUTF8String:pair.first.c_str()]];
        }
      }

      resolve(@{
        @"labeledCount": @(speechSpans.size()),
        @"dominantLanguage": [NSString stringWithUTF8String:dominantLanguage.c_str()],
        @"distribution": distDict,
        @"switches": switchesArray,
        @"segments": segmentsArray,
      });
    } @catch (NSException *exception) {
      reject(@"LANGUAGE_ID_IDENTIFY_FAILED",
             [NSString stringWithFormat:@"Language identification labeling failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"LANGUAGE_ID_IDENTIFY_FAILED",
             [NSString stringWithFormat:@"Language identification labeling failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

@end
