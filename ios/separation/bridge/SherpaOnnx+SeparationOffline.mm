#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "OfflineAudioViewError.h"
#include "SoReject.h"
#include "PaAdoptProducerAudio.h"
#include "sherpa-onnx-separation-wrapper.h"
#include "../core/SeparationBridgeState.h"
#include "../SeparationOfflineLivePipelineWorker.h"
#include "SegmentRegistry.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "sherpa-onnx-model-path-fill.h"

#include <chrono>
#include <map>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

std::optional<std::string> OptionalUtf8String(NSString *value) {
  if (value == nil || [value length] == 0) {
    return std::nullopt;
  }
  return std::string([value UTF8String]);
}

void FillSeparationModelPathsFromDict(
    NSDictionary *dict,
    sherpaonnx::SeparationModelPaths &paths
) {
  if (![dict isKindOfClass:[NSDictionary class]]) {
    return;
  }
  std::map<std::string, std::string> pathMap;
  for (NSString *key in dict) {
    id value = dict[key];
    if ([value isKindOfClass:[NSString class]] && [(NSString *)value length] > 0) {
      pathMap[std::string([key UTF8String])] = std::string([(NSString *)value UTF8String]);
    }
  }
  sherpaonnx::FillSeparationModelPathsFromStringMap(pathMap, paths);
}

/**
 * Stops the live pipeline of the instance, waits and drops it. False when it still runs after the
 * wait (it stays registered and tracked): a start that replaces it is rejected, never run next to
 * it on the same engine.
 */
bool StopActiveSeparationLivePipeline(const std::string &instanceIdStr) {
  std::string pipelineId;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
    auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
    if (it == sherpaonnx::separation::bridge::g_separation_instances.end()) {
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
      std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
      auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
      if (it != sherpaonnx::separation::bridge::g_separation_instances.end()) it->second->activeLivePipelineId = pipelineId;
    }
    return false;
  }
  return true;
}

struct SeparationInitScalars {
  int32_t numThreads = 1;
  bool debug = false;
  std::optional<std::string> provider;
};

SeparationInitScalars ParseSeparationInitScalars(
    const JS::NativeSherpaOnnx::SeparationInitBridgeOptions &options
) {
  SeparationInitScalars scalars;
  auto numThreads = options.numThreads();
  if (numThreads.has_value()) {
    scalars.numThreads = MAX(1, (int32_t)numThreads.value());
  }
  auto debug = options.debug();
  if (debug.has_value()) {
    scalars.debug = debug.value();
  }
  scalars.provider = OptionalUtf8String(options.provider());
  return scalars;
}

std::string ModelTypeOrAuto(NSString *modelType) {
  if (modelType == nil || [modelType length] == 0) {
    return "auto";
  }
  return std::string([modelType UTF8String]);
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
    // The codegen options struct only lives for the duration of this call, so
    // copy every field into an owned local before the block runs on another queue.
    NSString *initModeValue = options.initMode();
    NSString *modelType = options.modelType();
    id pathsRaw = options.modelPaths();
    NSString *modelDir = options.modelDir();
    const SeparationInitScalars scalars = ParseSeparationInitScalars(options);

    SherpaOnnxRunModelLifecycle(@"separation", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  NSString *initMode = initModeValue;
  if (initMode == nil || [initMode length] == 0) {
    initMode = @"auto";
  }
  const bool isCustomInit = [initMode isEqualToString:@"custom"];
  const std::string instanceIdStr = [instanceId UTF8String];

  @try {
    // The model load below takes seconds; g_separation_mutex is held only for the swap
    // after it, so other instances stay reachable. The new engine is built on its own
    // wrapper and replaces the instance's previous one when it is done.
    auto wrapper = std::make_unique<sherpaonnx::SeparationWrapper>();

    sherpaonnx::SeparationInitializeResult result;
    if (isCustomInit) {
      if (modelType == nil || [modelType length] == 0 || [modelType isEqualToString:@"auto"]) {
        reject(@"SEPARATION_INIT_FAILED", @"modelType is required for initMode custom", nil);
        return;
      }
      NSDictionary *pathsDict =
          [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
      if (pathsDict == nil || pathsDict.count == 0) {
        reject(@"SEPARATION_INIT_FAILED", @"modelPaths is required for initMode custom", nil);
        return;
      }

      sherpaonnx::SeparationModelPaths paths;
      FillSeparationModelPathsFromDict(pathsDict, paths);
      result = wrapper->initializeCustom(
          std::string([modelType UTF8String]),
          paths,
          scalars.numThreads,
          scalars.provider,
          scalars.debug);
    } else {
      if (modelDir == nil || [modelDir length] == 0) {
        reject(@"SEPARATION_INIT_FAILED", @"modelDir is required for initMode auto", nil);
        return;
      }
      result = wrapper->initialize(
          std::string([modelDir UTF8String]),
          ModelTypeOrAuto(modelType),
          scalars.numThreads,
          scalars.provider,
          scalars.debug);
    }

    {
      // A failed init removes the instance, as before.
      std::shared_ptr<sherpaonnx::SeparationWrapper> replaced;
      std::unique_ptr<sherpaonnx::separation::bridge::SeparationInstanceState> erased;
      {
        std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
        auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
        if (!result.success) {
          if (it != sherpaonnx::separation::bridge::g_separation_instances.end()) {
            erased = std::move(it->second);
            sherpaonnx::separation::bridge::g_separation_instances.erase(it);
          }
        } else {
          if (it == sherpaonnx::separation::bridge::g_separation_instances.end()) {
            it = sherpaonnx::separation::bridge::g_separation_instances
                     .emplace(instanceIdStr,
                              std::make_unique<sherpaonnx::separation::bridge::SeparationInstanceState>())
                     .first;
          }
          replaced = std::move(it->second->wrapper);
          it->second->wrapper = std::move(wrapper);
        }
      }
    }

    if (!result.success) {
      NSString *errorMsg = result.error.empty()
          ? @"Failed to initialize separation"
          : [NSString stringWithUTF8String:result.error.c_str()];
      RCTLogWarn(@"[SherpaOnnxSeparation] initializeSeparation failed: %@", errorMsg);
      if (result.outOfMemory) {
        SherpaRejectOutOfMemory(reject, kOfflineOomCode, errorMsg, result.providerReport);
      } else {
        SherpaRejectInit(reject, @"SEPARATION_INIT_FAILED", errorMsg, result.providerReport);
      }
      return;
    }

    NSMutableArray *detectedModelsArray = [NSMutableArray array];
    for (const auto &model : result.detectedModels) {
      [detectedModelsArray addObject:@{
        @"type": [NSString stringWithUTF8String:model.type.c_str()] ?: @"",
        @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()] ?: @""
      }];
    }

    resolve(@{
      @"success": @YES,
      @"detectedModels": detectedModelsArray,
      @"modelType": [NSString stringWithUTF8String:result.modelType.c_str()] ?: @"unknown",
      @"sampleRate": @(result.sampleRate),
      @"numStems": @(result.numStems),
      @"executionProvider": SherpaExecutionProviderString(result.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(result.providerReport),
    });
  } @catch (NSException *exception) {
    reject(@"SEPARATION_INIT_FAILED",
           [NSString stringWithFormat:@"Separation init failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"SEPARATION_INIT_FAILED",
           [NSString stringWithFormat:@"Separation init failed: %@", @"unexpected native error"],
           nil);
  }
    });
}

- (void)separateOfflineAudioBuffers:(NSString *)instanceId
                    audioInBufferId:(NSString *)audioInBufferId
                 audioOutBufferIds:(NSArray<NSString *> *)audioOutBufferIds
                       operationId:(NSString *)operationId
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(@"SEPARATION_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }
  if (audioOutBufferIds == nil || audioOutBufferIds.count == 0) {
    reject(@"SEPARATION_BUFFER_NOT_FOUND", @"audioOutBufferIds is required", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string audioInId = [audioInBufferId UTF8String];

  // The engine is looked up here, on the module queue, in call order: a destroySeparation that
  // follows can only defer the engine's free, never make this call fail. The feature mutex
  // covers only the lookup; the run is off the module queue and holds this engine's own lock.
  std::shared_ptr<sherpaonnx::SeparationWrapper> wrapperRef;
  std::shared_ptr<std::mutex> engineMutex;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
    auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
    if (it != sherpaonnx::separation::bridge::g_separation_instances.end()) {
      wrapperRef = it->second->wrapper;
      engineMutex = it->second->engineMutex;
    }
  }
  if (wrapperRef == nullptr || engineMutex == nullptr) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"Separation instance not found", nil);
    return;
  }
  SherpaOnnxRunInference(@"separation", instanceId, ^{

  if (audioInId.find("off_") != 0) {
    reject(@"SEPARATION_BUFFER_KIND_MISMATCH",
           [NSString stringWithFormat:@"Expected offline audio buffer (off_*) for audioIn, got: %@", audioInBufferId],
           nil);
    return;
  }

  int expectedStems = 0;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
    auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
    if (it == sherpaonnx::separation::bridge::g_separation_instances.end() ||
        it->second->wrapper == nullptr) {
      reject(@"SEPARATION_INVALID_ARGUMENT", @"Separation instance not found", nil);
      return;
    }
    expectedStems = it->second->wrapper->getNumStems();
  }

  if (static_cast<NSInteger>(expectedStems) != (NSInteger)audioOutBufferIds.count) {
    reject(@"SEPARATION_STEM_COUNT_MISMATCH",
           [NSString stringWithFormat:@"Expected %d output buffers, got %lu",
                                      expectedStems,
                                      (unsigned long)audioOutBufferIds.count],
           nil);
    return;
  }

  std::vector<std::string> audioOutIds;
  audioOutIds.reserve(audioOutBufferIds.count);
  for (NSString *outId in audioOutBufferIds) {
    if (outId == nil || [outId length] == 0) {
      reject(@"SEPARATION_BUFFER_NOT_FOUND", @"Output buffer id is empty", nil);
      return;
    }
    std::string outIdStr = [outId UTF8String];
    if (outIdStr.find("off_") != 0) {
      reject(@"SEPARATION_BUFFER_KIND_MISMATCH",
             [NSString stringWithFormat:@"Expected offline audio buffer (off_*) for audioOut, got: %@", outId],
             nil);
      return;
    }
    int outNumSamples = 0;
    int outSampleRate = 0;
    std::string errCode;
    std::string errMsg;
    if (!pa_get_offline_metadata(outIdStr, &outSampleRate, &outNumSamples, &errCode, &errMsg)) {
      reject(@"SEPARATION_BUFFER_NOT_FOUND",
             [NSString stringWithFormat:@"Offline audio buffer not found: %@", outId],
             nil);
      return;
    }
    if (outNumSamples != 0) {
      reject(@"SEPARATION_OUTPUT_NOT_EMPTY",
             [NSString stringWithFormat:@"Output offline audio buffer must be empty: %@", outId],
             nil);
      return;
    }
    audioOutIds.push_back(outIdStr);
  }

  int inSampleRate = 0;
  int inNumSamples = 0;
  std::string errCode;
  std::string errMsg;
  if (!pa_get_offline_metadata(audioInId, &inSampleRate, &inNumSamples, &errCode, &errMsg)) {
    reject(@"SEPARATION_BUFFER_NOT_FOUND",
           [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioInBufferId],
           nil);
    return;
  }
  if (inSampleRate <= 0 || inNumSamples <= 0) {
    reject(@"SEPARATION_BUFFER_EMPTY",
           [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioInBufferId],
           nil);
    return;
  }

  @try {
    PaOfflineSampleView pcmView;
    sherpaonnx::SeparationProcessResult processResult;
    std::string runProvider = "cpu";
    try {
      std::string pcmErrCode;
      std::string pcmErrMsg;
      if (!pa_acquire_offline_sample_view(audioInId, -1, -1, &pcmView, &pcmErrCode, &pcmErrMsg)) {
        // Missing: SEPARATION_BUFFER_NOT_FOUND; a file changed in place keeps its audio code.
        SoRejectIfFailed(so_offline_audio_view_error("SEPARATION_BUFFER_NOT_FOUND", audioInId,
                                                     pcmErrCode, pcmErrMsg),
                         reject);
        return;
      }
      if (pcmView.count == 0 || pcmView.data == nullptr) {
        reject(@"SEPARATION_BUFFER_EMPTY",
               [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioInBufferId],
               nil);
        return;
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

      {
        std::lock_guard<std::mutex> engineLock(*engineMutex);
        processResult = wrapperRef->processMonoSamples(
            pcmView.data, static_cast<int32_t>(pcmView.count), pcmView.sampleRate, onProgress);
        runProvider = wrapperRef->executionProvider();
      }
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  std::string instanceIdStr = [instanceId UTF8String];
  std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
  auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
  if (it == sherpaonnx::separation::bridge::g_separation_instances.end() ||
      it->second->wrapper == nullptr) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"Separation instance not found", nil);
    return;
  }
  resolve(@(it->second->wrapper->getSampleRate()));
}

- (void)getSeparationNumStems:(NSString *)instanceId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  std::string instanceIdStr = [instanceId UTF8String];
  std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
  auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
  if (it == sherpaonnx::separation::bridge::g_separation_instances.end() ||
      it->second->wrapper == nullptr) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"Separation instance not found", nil);
    return;
  }
  resolve(@(it->second->wrapper->getNumStems()));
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
  if (!instanceId) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"Separation instance not found", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  int expectedStems = 0;
  bool hasInstance = false;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
    auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
    if (it != sherpaonnx::separation::bridge::g_separation_instances.end() &&
        it->second->wrapper != nullptr) {
      hasInstance = true;
      expectedStems = it->second->wrapper->getNumStems();
    }
  }
  if (!hasInstance) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"Separation instance not found", nil);
    return;
  }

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

  if (!StopActiveSeparationLivePipeline(instanceIdStr)) {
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
    instanceIdStr
  );

  {
    std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
    auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
    if (it != sherpaonnx::separation::bridge::g_separation_instances.end()) {
      it->second->activeLivePipelineId = pipelineId;
    }
  }

  try {
    // A start() that throws leaves no registered pipeline behind.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
  } catch (...) {
    // Nor an active pipeline id on the instance.
    std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
    auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
    if (it != sherpaonnx::separation::bridge::g_separation_instances.end() &&
        it->second->activeLivePipelineId == pipelineId) {
      it->second->activeLivePipelineId.clear();
    }
    throw;
  }

  resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] });
  });
}

- (void)destroySeparation:(NSString *)instanceId
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"separation", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"SEPARATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  const std::string instanceIdStr = [instanceId UTF8String];
  (void)StopActiveSeparationLivePipeline(instanceIdStr);
  std::lock_guard<std::mutex> lock(sherpaonnx::separation::bridge::g_separation_mutex);
  auto it = sherpaonnx::separation::bridge::g_separation_instances.find(instanceIdStr);
  if (it != sherpaonnx::separation::bridge::g_separation_instances.end()) {
    // Drop the map's reference only: a run in progress holds its own, and the engine is
    // released when the last reference goes (the wrapper's destructor releases it).
    sherpaonnx::separation::bridge::g_separation_instances.erase(it);
  }
  resolve(nil);
    });
}

@end
