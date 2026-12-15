#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "OfflineRunCodes.h"
#include "SoReject.h"
#include "SegTypes.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../core/AudioTaggingBridgeState.h"

#include "sherpa-onnx-audio-tagging-init.h"
#include "sherpa-onnx-audio-tagging-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"

#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

namespace {

using AudioTaggingLease = sherpaonnx::SoEngineLease<sherpaonnx::AudioTaggingWrapper>;

/** Rejects with the code of `error` (the audio tagging code row of the shared C++). */
void RejectAudioTagging(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kAudioTaggingCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

/** The lease of `iid`, or none after rejecting AUDIO_TAGGING_INVALID_ARGUMENT / AUDIO_TAGGING_INSTANCE_NOT_FOUND. */
AudioTaggingLease AcquireAudioTaggingOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  AudioTaggingLease lease = AudioTaggingEngines().acquire(iid, &status);
  if (!lease) RejectAudioTagging(reject, sherpaonnx::SoRegistryError(status, "audio tagging", iid));
  return lease;
}

}  // namespace

@implementation SherpaOnnx (AudioTagging)

- (void)initializeAudioTagging:(NSString *)instanceId
                       options:(JS::NativeSherpaOnnx::AudioTaggingInitBridgeOptions &)options
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const std::string iid = AudioTaggingInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kAudioTaggingCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of audio_tagging/sherpa-onnx-audio-tagging-init.h,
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
  putNumber("topK", options.topK());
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
    SherpaRejectInitFailure(reject, sherpaonnx::kAudioTaggingCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            "modelPaths: " + pathError, "");
    return;
  }

  SherpaOnnxRunModelLifecycle(@"audioTagging", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::AudioTaggingEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveAudioTaggingInit(optionMap, pathMap, &config);
  sherpaonnx::AudioTaggingInitializeResult load;
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = AudioTaggingEngines().reinit(
        iid,
        [&](sherpaonnx::AudioTaggingWrapper &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { AudioTaggingLivePipelines().stopActive(iid); });
    error = sherpaonnx::SoRegistryError(status, "audio tagging", iid, sherpaonnx::AudioTaggingLoadError(load));
  }
  if (error.failed()) {
    RCTLogWarn(@"[SherpaOnnx:audioTagging] initializeAudioTagging failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kAudioTaggingCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  resolve(@{
    @"success": @YES,
    @"modelType": [NSString stringWithUTF8String:config.modelType.c_str()] ?: @"unknown",
    @"topK": @(config.topK),
    @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
    @"providerAttempts": SherpaProviderAttempts(load.providerReport),
  });
  });
}

- (void)tagAudioOffline:(NSString *)instanceId
          audioBufferId:(NSString *)audioBufferId
                   topK:(NSNumber *)topK
            startSample:(NSNumber *)startSample
              endSample:(NSNumber *)endSample
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded), then the arguments. Leased here, on
  // the module queue, in call order: a re-init that follows waits for the run (or answers busy), a
  // destroy resolves at once and the engine is released when the run ends.
  const std::string instanceIdStr = AudioTaggingInstanceIdOf(instanceId);
  AudioTaggingLease lease = AcquireAudioTaggingOrReject(instanceIdStr, reject);
  if (!lease) return;
  auto engine = std::make_shared<AudioTaggingLease>(std::move(lease));
  if (audioBufferId == nil || [audioBufferId length] == 0) {
    reject(@"AUDIO_TAGGING_BUFFER_NOT_FOUND", @"audioBufferId is required", nil);
    return;
  }

  const bool hasStart = startSample != nil;
  const bool hasEnd = endSample != nil;
  if (hasStart != hasEnd) {
    reject(@"AUDIO_TAGGING_INVALID_ARGUMENT",
           @"startSample and endSample must both be provided or both omitted",
           nil);
    return;
  }

  const std::string audioInId = [audioBufferId UTF8String];

  // One shared preflight (kind, existence, not empty), the same on both platforms.
  PaOfflineSampleView wholeView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kAudioTagging, audioInId, -1, -1,
                                                &wholeView),
                       reject)) {
    return;
  }
  const int inSampleRate = wholeView.sampleRate;
  const int inNumSamples = static_cast<int>(wholeView.count);
  wholeView = PaOfflineSampleView{};

  const int32_t effectiveTopK = topK != nil
      ? std::max<int32_t>(1, static_cast<int32_t>([topK intValue]))
      : (*engine)->defaultTopK();

  dispatch_async(SherpaOnnxInstanceQueue(@"audioTagging", instanceId), ^{
    @try {
      int sampleRate = inSampleRate;
      int rangeStart = -1;
      int rangeEnd = -1;
      if (hasStart) {
        const int start = std::max(0, static_cast<int>(std::floor([startSample doubleValue])));
        const int endRaw = std::max(start, static_cast<int>(std::floor([endSample doubleValue])));
        const int end = std::min(endRaw, inNumSamples);
        if (end <= start) {
          resolve(@{
            @"events": @[],
            @"audioDurationUs": @(0.0),
            @"elapsedMs": @(0.0),
            @"topK": @(effectiveTopK),
          });
          return;
        }
        rangeStart = start;
        rangeEnd = end;
        RCTLogInfo(@"[SherpaOnnx:audioTagging] tagOffline slice instanceId=%@ bufferId=%@ startSample=%d endSample=%d frameCount=%d",
                   instanceId, audioBufferId, start, end, end - start);
      }

      PaOfflineSampleView pcmView;
      if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kAudioTagging, audioInId,
                                                    rangeStart, rangeEnd, &pcmView),
                           reject)) {
        return;
      }
      sampleRate = pcmView.sampleRate;

      const auto t0 = std::chrono::steady_clock::now();
      const int64_t audioDurationUs =
          seg_frames_to_us(static_cast<int64_t>(pcmView.count), sampleRate);

      RCTLogInfo(@"[SherpaOnnx:audioTagging] tagOffline instanceId=%@ bufferId=%@ sampleRate=%d numSamples=%zu topK=%d",
                 instanceId, audioBufferId, sampleRate, pcmView.count, (int)effectiveTopK);

      const auto computed = (*engine)->compute(
          pcmView.data, static_cast<int32_t>(pcmView.count), sampleRate,
          std::optional<int32_t>(effectiveTopK));
      if (!computed.success) {
        NSString *msg = computed.error.empty()
            ? @"Audio tagging compute failed"
            : [NSString stringWithUTF8String:computed.error.c_str()];
        SherpaRejectRun(reject,
                        computed.outOfMemory ? @"AUDIO_TAGGING_OUT_OF_MEMORY" : @"AUDIO_TAGGING_TAG_FAILED",
                        computed.errorCode, msg, (*engine)->executionProvider());
        return;
      }

      NSMutableArray *events = [NSMutableArray arrayWithCapacity:computed.events.size()];
      for (const auto &ev : computed.events) {
        [events addObject:@{
          @"name": [NSString stringWithUTF8String:ev.name.c_str()] ?: @"",
          @"index": @(ev.index),
          @"prob": @(ev.prob),
        }];
      }

      const auto t1 = std::chrono::steady_clock::now();
      const double elapsedMs =
          std::chrono::duration<double, std::milli>(t1 - t0).count();

      RCTLogInfo(@"[SherpaOnnx:audioTagging] tagOffline done instanceId=%@ eventCount=%lu elapsedMs=%.1f",
                 instanceId, (unsigned long)events.count, elapsedMs);

      resolve(@{
        @"events": events,
        @"audioDurationUs": @((double)audioDurationUs),
        @"elapsedMs": @(elapsedMs),
        @"topK": @(effectiveTopK),
      });
    } @catch (NSException *exception) {
      reject(@"AUDIO_TAGGING_TAG_FAILED",
             [NSString stringWithFormat:@"Audio tagging failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"AUDIO_TAGGING_TAG_FAILED",
             [NSString stringWithFormat:@"Audio tagging failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

- (void)destroyAudioTagging:(NSString *)instanceId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunModelLifecycle(@"audioTagging", ^{
  // Deferred-free: the id is gone at once (a new use is AUDIO_TAGGING_INSTANCE_NOT_FOUND), the live
  // pipeline stops, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is AUDIO_TAGGING_INVALID_ARGUMENT.
  const std::string iid = AudioTaggingInstanceIdOf(instanceId);
  const sherpaonnx::SoRegistryStatus status =
      AudioTaggingEngines().remove(iid, [&] { AudioTaggingLivePipelines().stopActive(iid); });
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    RejectAudioTagging(reject, sherpaonnx::SoRegistryError(status, "audio tagging", iid));
    return;
  }
  resolve(nil);
  });
}

@end
