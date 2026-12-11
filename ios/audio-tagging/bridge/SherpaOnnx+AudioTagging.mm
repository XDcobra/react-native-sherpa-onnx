#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "OfflineAudioViewError.h"
#include "SoReject.h"
#include "SegTypes.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../core/AudioTaggingBridgeState.h"

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-audio-tagging.h"

#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

std::optional<std::string> OptionalUtf8(NSString *value) {
  if (value == nil || [value length] == 0) return std::nullopt;
  return std::string([value UTF8String]);
}

NSString *KindToNSString(sherpaonnx::AudioTaggingModelKind kind) {
  switch (kind) {
    case sherpaonnx::AudioTaggingModelKind::kCed:
      return @"ced";
    case sherpaonnx::AudioTaggingModelKind::kZipformer:
      return @"zipformer";
    default:
      return @"unknown";
  }
}

sherpaonnx::AudioTaggingModelKind ParseKind(const std::string &modelType) {
  if (modelType == "ced") return sherpaonnx::AudioTaggingModelKind::kCed;
  if (modelType == "zipformer") return sherpaonnx::AudioTaggingModelKind::kZipformer;
  return sherpaonnx::AudioTaggingModelKind::kUnknown;
}

void FillPathsFromDict(NSDictionary *dict, sherpaonnx::AudioTaggingModelPaths &paths) {
  if (![dict isKindOfClass:[NSDictionary class]]) return;
  std::map<std::string, std::string> pathMap;
  for (NSString *key in dict) {
    id value = dict[key];
    if ([value isKindOfClass:[NSString class]] && [(NSString *)value length] > 0) {
      pathMap[std::string([key UTF8String])] = std::string([(NSString *)value UTF8String]);
    }
  }
  sherpaonnx::FillAudioTaggingModelPathsFromStringMap(pathMap, paths);
}

}  // namespace

@implementation SherpaOnnx (AudioTagging)

- (void)initializeAudioTagging:(NSString *)instanceId
                       options:(JS::NativeSherpaOnnx::AudioTaggingInitBridgeOptions &)options
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"AUDIO_TAGGING_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  NSString *initMode = options.initMode();
  if (initMode == nil || [initMode length] == 0) {
    initMode = @"auto";
  }
  const bool isCustomInit = [initMode isEqualToString:@"custom"];
  const std::string instanceIdStr = [instanceId UTF8String];

  const int32_t topK = options.topK().has_value()
      ? std::max<int32_t>(1, static_cast<int32_t>(options.topK().value()))
      : 5;
  const int32_t numThreads = options.numThreads().has_value()
      ? std::max<int32_t>(1, static_cast<int32_t>(options.numThreads().value()))
      : 1;
  const bool debug = options.debug().has_value() ? options.debug().value() : false;
  std::string provider = "cpu";
  if (options.provider() != nil && [options.provider() length] > 0) {
    provider = [options.provider() UTF8String];
  }

  std::string modelTypeStr = "auto";
  if (options.modelType() != nil && [options.modelType() length] > 0) {
    modelTypeStr = [options.modelType() UTF8String];
  }

  std::string modelPath;
  std::string labelsPath;
  std::string resolvedModelType;

  if (isCustomInit) {
    if (modelTypeStr.empty() || modelTypeStr == "auto") {
      reject(@"AUDIO_TAGGING_INIT_FAILED",
             @"custom init requires a concrete modelType (ced|zipformer)", nil);
      return;
    }
    const auto kind = ParseKind(modelTypeStr);
    if (kind == sherpaonnx::AudioTaggingModelKind::kUnknown) {
      reject(@"AUDIO_TAGGING_INIT_FAILED",
             [NSString stringWithFormat:@"Unsupported audio tagging model type: %s",
                                        modelTypeStr.c_str()],
             nil);
      return;
    }
    id pathsRaw = options.modelPaths();
    NSDictionary *pathsDict =
        [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
    if (pathsDict == nil || pathsDict.count == 0) {
      reject(@"AUDIO_TAGGING_INIT_FAILED", @"modelPaths is required for initMode custom", nil);
      return;
    }
    sherpaonnx::AudioTaggingModelPaths paths;
    FillPathsFromDict(pathsDict, paths);
    auto validation = sherpaonnx::ValidateAudioTaggingPaths(kind, paths, "custom");
    if (!validation.ok) {
      NSString *msg = validation.error.empty()
          ? @"Invalid custom audio tagging model paths"
          : [NSString stringWithUTF8String:validation.error.c_str()];
      reject(@"AUDIO_TAGGING_INIT_FAILED", msg, nil);
      return;
    }
    modelPath = paths.model;
    labelsPath = paths.labels;
    resolvedModelType = modelTypeStr;
  } else {
    NSString *modelDir = options.modelDir();
    if (modelDir == nil || [modelDir length] == 0) {
      reject(@"AUDIO_TAGGING_INIT_FAILED", @"modelDir is required for initMode auto", nil);
      return;
    }
    std::string quantStr;
    if (options.quantization() != nil && [options.quantization() length] > 0) {
      quantStr = [options.quantization() UTF8String];
    }
    const auto detect = sherpaonnx::DetectAudioTaggingModel(
        OptionalUtf8(modelDir),
        std::nullopt,
        modelTypeStr,
        quantStr);
    if (!detect.ok) {
      NSString *msg = detect.error.empty()
          ? @"Failed to detect audio tagging model"
          : [NSString stringWithUTF8String:detect.error.c_str()];
      reject(@"AUDIO_TAGGING_INIT_FAILED", msg, nil);
      return;
    }
    if (detect.selectedKind == sherpaonnx::AudioTaggingModelKind::kUnknown) {
      reject(@"AUDIO_TAGGING_INIT_FAILED", @"Detected unsupported audio tagging model type", nil);
      return;
    }
    modelPath = detect.paths.model;
    labelsPath = detect.paths.labels;
    resolvedModelType = [KindToNSString(detect.selectedKind) UTF8String];
  }

  if (modelPath.empty() || labelsPath.empty()) {
    reject(@"AUDIO_TAGGING_INIT_FAILED", @"model and labels paths are required", nil);
    return;
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"audioTagging", instanceId), ^{
    @try {
      RCTLogInfo(@"[SherpaOnnx:audioTagging] init branch=%@ instanceId=%@ modelType=%@ topK=%d model=%s",
                 initMode, instanceId,
                 [NSString stringWithUTF8String:resolvedModelType.c_str()],
                 (int)topK, modelPath.c_str());

      auto wrapper = std::make_shared<sherpaonnx::AudioTaggingWrapper>();
      const auto init = wrapper->initialize(
          resolvedModelType, modelPath, labelsPath, topK, numThreads, provider, debug);
      if (!init.success) {
        NSString *msg = init.error.empty()
            ? @"Failed to create AudioTaggingWrapper"
            : [NSString stringWithUTF8String:init.error.c_str()];
        if (init.outOfMemory) {
        SherpaRejectOutOfMemory(reject, @"AUDIO_TAGGING_OUT_OF_MEMORY", msg, init.providerReport);
      } else {
        SherpaRejectInit(reject, @"AUDIO_TAGGING_INIT_FAILED", msg, init.providerReport);
      }
        return;
      }

      auto state = std::make_shared<sherpaonnx::audio_tagging::bridge::AudioTaggingInstanceState>();
      state->wrapper = std::move(wrapper);
      state->defaultTopK = topK;
      state->numThreads = numThreads;
      state->provider = provider;
      state->modelType = resolvedModelType;

      sherpaonnx::audio_tagging::bridge::RemoveAudioTagging(instanceIdStr);
      {
        std::lock_guard<std::mutex> lock(
            sherpaonnx::audio_tagging::bridge::g_audio_tagging_mutex);
        sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances[instanceIdStr] = state;
      }

      resolve(@{
        @"success": @YES,
        @"modelType": [NSString stringWithUTF8String:resolvedModelType.c_str()] ?: @"unknown",
        @"executionProvider": SherpaExecutionProviderString(init.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(init.providerReport),
      });
    } @catch (NSException *exception) {
      reject(@"AUDIO_TAGGING_INIT_FAILED",
             [NSString stringWithFormat:@"Audio tagging init failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"AUDIO_TAGGING_INIT_FAILED",
             [NSString stringWithFormat:@"Audio tagging init failed: %@", @"unexpected native error"],
             nil);
    }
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"AUDIO_TAGGING_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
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

  const std::string instanceIdStr = [instanceId UTF8String];
  const std::string audioInId = [audioBufferId UTF8String];

  if (audioInId.find("off_") != 0) {
    reject(@"AUDIO_TAGGING_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline audio buffer (off_*), got: %@", audioBufferId],
           nil);
    return;
  }

  auto state = sherpaonnx::audio_tagging::bridge::LookupAudioTagging(instanceIdStr);
  if (!state || !state->isReady()) {
    reject(@"AUDIO_TAGGING_NOT_INITIALIZED",
           [NSString stringWithFormat:@"Audio tagging instance not found: %@", instanceId],
           nil);
    return;
  }

  int inSampleRate = 0;
  int inNumSamples = 0;
  std::string errCode;
  std::string errMsg;
  if (!pa_get_offline_metadata(audioInId, &inSampleRate, &inNumSamples, &errCode, &errMsg)) {
    reject(@"AUDIO_TAGGING_BUFFER_NOT_FOUND",
           [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioBufferId],
           nil);
    return;
  }
  if (inSampleRate <= 0 || inNumSamples <= 0) {
    reject(@"AUDIO_TAGGING_BUFFER_EMPTY",
           [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioBufferId],
           nil);
    return;
  }

  const int32_t effectiveTopK = topK != nil
      ? std::max<int32_t>(1, static_cast<int32_t>([topK intValue]))
      : state->defaultTopK;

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
      std::string sliceErrCode;
      std::string sliceErrMsg;
      if (!pa_acquire_offline_sample_view(audioInId, rangeStart, rangeEnd, &pcmView, &sliceErrCode,
                                          &sliceErrMsg) ||
          pcmView.count == 0 || pcmView.data == nullptr) {
        // A view that failed is the buffer's coded error (missing: the module's not-found code;
        // a file changed in place or a bad range keep their audio code); a good view without
        // samples is an empty buffer.
        if (!sliceErrCode.empty()) {
          SoRejectIfFailed(so_offline_audio_view_error("AUDIO_TAGGING_BUFFER_NOT_FOUND", audioInId, sliceErrCode,
                                                       sliceErrMsg),
                           reject);
          return;
        }
        reject(@"AUDIO_TAGGING_BUFFER_EMPTY",
               [NSString stringWithFormat:@"Offline audio buffer is empty: %@", audioBufferId],
               nil);
        return;
      }
      sampleRate = pcmView.sampleRate;

      const auto t0 = std::chrono::steady_clock::now();
      const int64_t audioDurationUs =
          seg_frames_to_us(static_cast<int64_t>(pcmView.count), sampleRate);

      RCTLogInfo(@"[SherpaOnnx:audioTagging] tagOffline instanceId=%@ bufferId=%@ sampleRate=%d numSamples=%zu topK=%d",
                 instanceId, audioBufferId, sampleRate, pcmView.count, (int)effectiveTopK);

      const auto computed = state->wrapper->compute(
          pcmView.data, static_cast<int32_t>(pcmView.count), sampleRate,
          std::optional<int32_t>(effectiveTopK));
      if (!computed.success) {
        NSString *msg = computed.error.empty()
            ? @"Audio tagging compute failed"
            : [NSString stringWithUTF8String:computed.error.c_str()];
        SherpaRejectRun(reject,
                        computed.outOfMemory ? @"AUDIO_TAGGING_OUT_OF_MEMORY" : @"AUDIO_TAGGING_TAG_FAILED",
                        computed.errorCode, msg, state->wrapper->executionProvider());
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
  if (instanceId == nil || [instanceId length] == 0) {
    resolve(nil);
    return;
  }
  const std::string instanceIdStr = [instanceId UTF8String];
  dispatch_async(SherpaOnnxInstanceQueue(@"audioTagging", instanceId), ^{
    // Stop any live overload pipeline before destroying the tagger.
    std::string pipelineId;
    {
      std::lock_guard<std::mutex> lock(sherpaonnx::audio_tagging::bridge::g_audio_tagging_mutex);
      auto it = sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.find(instanceIdStr);
      if (it != sherpaonnx::audio_tagging::bridge::g_audio_tagging_instances.end()) {
        pipelineId = it->second->activeLivePipelineId;
        it->second->activeLivePipelineId.clear();
      }
    }
    if (!pipelineId.empty()) {
      std::shared_ptr<StreamingPipelineWorker> worker;
      {
        std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
        auto it = g_streaming_pipelines.find(pipelineId);
        if (it != g_streaming_pipelines.end()) {
          worker = it->second;
        }
      }
      if (worker) {
        so_mark_streaming_pipeline_stop_requested(pipelineId, worker);
        worker->stop();
        using namespace std::chrono_literals;
        const auto deadline = std::chrono::steady_clock::now() + 120s;
        while (worker->isRunning() && std::chrono::steady_clock::now() < deadline) {
          std::this_thread::sleep_for(20ms);
        }
        so_record_stopped_streaming_pipeline(pipelineId, worker);
        so_drop_streaming_pipeline(pipelineId, worker);
        worker->release();
      }
    }
    sherpaonnx::audio_tagging::bridge::RemoveAudioTagging(instanceIdStr);
    resolve(nil);
  });
}

@end
