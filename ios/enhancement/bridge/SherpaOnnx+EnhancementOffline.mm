#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "../core/EnhancementBridgeState.h"
#include "../EnhancementOfflineLivePipelineWorker.h"
#include "SegmentRegistry.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

void StopActiveEnhancementLivePipeline(const std::string &instanceIdStr) {
  std::string pipelineId;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
    auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
    if (it == sherpaonnx::enhancement::bridge::g_enhancement_instances.end()) {
      return;
    }
    pipelineId = it->second->activeLivePipelineId;
    it->second->activeLivePipelineId.clear();
  }
  if (pipelineId.empty()) {
    return;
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
    return;
  }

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

}  // namespace

@implementation SherpaOnnx (Enhancement)

static NSString *const kOfflineOomCode = @"ENHANCEMENT_OUT_OF_MEMORY";
static NSString *const kOfflineEnhancementOomMessage =
    @"Not enough memory for offline enhancement. Please use a streaming mode for large inputs. "
    @"Alternatively, use the segmentation engine to process smaller segments with offline models "
    @"(see docs/segmentation-engine.md).";

- (void)enhanceOfflineAudioBuffers:(NSString *)instanceId
                   audioInBufferId:(NSString *)audioInBufferId
                  audioOutBufferId:(NSString *)audioOutBufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
  RCTLogInfo(
    @"[Enhancement] enhanceOfflineAudioBuffers called instanceId=%@ audioInBufferId=%@ audioOutBufferId=%@",
    instanceId,
    audioInBufferId,
    audioOutBufferId
  );
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"ENHANCEMENT_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }
  if (audioOutBufferId == nil || [audioOutBufferId length] == 0) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND", @"audioOutBufferId is required", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string audioInId = [audioInBufferId UTF8String];
  std::string audioOutId = [audioOutBufferId UTF8String];

  // The engine is looked up here, on the module queue, in call order: a destroyEnhancement
  // that follows can only defer the engine's free, never make this call fail. The feature
  // mutex covers only the lookup; the run is off the module queue and holds this engine's
  // own lock.
  std::shared_ptr<sherpaonnx::EnhancementWrapper> wrapperRef;
  std::shared_ptr<std::mutex> engineMutex;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
    auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
    if (it != sherpaonnx::enhancement::bridge::g_enhancement_instances.end()) {
      wrapperRef = it->second->wrapper;
      engineMutex = it->second->engineMutex;
    }
  }
  if (wrapperRef == nullptr || engineMutex == nullptr) {
    reject(@"ENHANCEMENT_INVALID_ARGUMENT", @"Enhancement instance not found", nil);
    return;
  }
  SherpaOnnxRunInference(@"enhancement", instanceId, ^{

  if (audioInId.find("off_") != 0) {
    reject(@"ENHANCEMENT_BUFFER_KIND_MISMATCH",
           [NSString stringWithFormat:@"Expected offline audio buffer (off_*) for audioIn, got: %@", audioInBufferId],
           nil);
    return;
  }

  if (audioOutId.find("off_") != 0) {
    reject(@"ENHANCEMENT_BUFFER_KIND_MISMATCH",
           [NSString stringWithFormat:@"Expected offline audio buffer (off_*) for audioOut, got: %@", audioOutBufferId],
           nil);
    return;
  }

  int inSampleRate = 0;
  int inNumSamples = 0;
  std::string errCode;
  std::string errMsg;
  if (!pa_get_offline_metadata(audioInId, &inSampleRate, &inNumSamples, &errCode, &errMsg)) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND",
           [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioInBufferId],
           nil);
    return;
  }

  int outSampleRate = 0;
  int outNumSamples = 0;
  if (!pa_get_offline_metadata(audioOutId, &outSampleRate, &outNumSamples, &errCode, &errMsg)) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND",
           [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioOutBufferId],
           nil);
    return;
  }

  if (inSampleRate <= 0 || inNumSamples <= 0) {
    RCTLogInfo(
      @"[Enhancement] input buffer invalid: bufferId=%@ sampleRate=%d numSamples=%d",
      audioInBufferId,
      inSampleRate,
      inNumSamples
    );
    reject(@"ENHANCEMENT_BUFFER_EMPTY",
           [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioInBufferId],
           nil);
    return;
  }

  if (outNumSamples != 0) {
    RCTLogInfo(
      @"[Enhancement] output buffer not empty: bufferId=%@ outNumSamples=%d outSampleRate=%d",
      audioOutBufferId,
      outNumSamples,
      outSampleRate
    );
    reject(@"ENHANCEMENT_OUTPUT_NOT_EMPTY",
           [NSString stringWithFormat:@"Output offline audio buffer must be empty: %@", audioOutBufferId],
           nil);
    return;
  }

  @try {
    PaOfflineSampleView pcmView;
    std::string pcmErrCode;
    std::string pcmErrMsg;
    if (!pa_acquire_offline_sample_view(audioInId, -1, -1, &pcmView, &pcmErrCode, &pcmErrMsg) ||
        pcmView.count == 0 || pcmView.data == nullptr) {
      RCTLogInfo(
        @"[Enhancement] offline view failed or empty: bufferId=%@ code=%s",
        audioInBufferId,
        pcmErrCode.c_str()
      );
      reject(@"ENHANCEMENT_BUFFER_EMPTY",
             [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioInBufferId],
             nil);
      return;
    }
    const int inputSr = pcmView.sampleRate;

    RCTLogInfo(
      @"[Enhancement] input view: bufferId=%@ inputSr=%d inputSamplesSize=%zu (metaSr=%d metaNumSamples=%d) outBufferId=%@",
      audioInBufferId,
      inputSr,
      pcmView.count,
      inSampleRate,
      inNumSamples,
      audioOutBufferId
    );

    sherpaonnx::EnhancedAudioResult enhancedResult;
    std::string runProvider = "cpu";
    {
      std::lock_guard<std::mutex> engineLock(*engineMutex);
      enhancedResult = wrapperRef->runSamples(
          pcmView.data, static_cast<int32_t>(pcmView.count), inputSr);
      runProvider = wrapperRef->executionProvider();
    }

    if (!enhancedResult.error.empty()) {
      if (enhancedResult.outOfMemory) {
        reject(kOfflineOomCode, kOfflineEnhancementOomMessage, nil);
        return;
      }
      SherpaRejectRun(reject, @"ENHANCEMENT_FAILED", enhancedResult.errorCode,
                      [NSString stringWithFormat:@"Enhancement failed: %s", enhancedResult.error.c_str()],
                      runProvider);
      return;
    }

    {
      std::string adoptErrCode;
      std::string adoptErrMsg;
      if (!pa_adopt_offline_samples_if_empty(audioOutId, std::move(enhancedResult.samples), &adoptErrCode, &adoptErrMsg, enhancedResult.sampleRate)) {
        reject(@"ENHANCEMENT_OUTPUT_NOT_EMPTY",
               [NSString stringWithFormat:@"Output buffer was populated concurrently: %@", audioOutBufferId],
               nil);
        return;
      }
    }

    // Upgrade output to mmap if it exceeds the threshold
    pa_upgradeToMmapIfNeeded(audioOutId);

    resolve(nil);
  } @catch (NSException *exception) {
    NSString *reason = exception.reason ?: @"";
    NSString *reasonLower = [reason lowercaseString];
    if ([reasonLower containsString:@"memory"] || [reasonLower containsString:@"alloc"]) {
      reject(kOfflineOomCode, kOfflineEnhancementOomMessage, nil);
      return;
    }
    reject(@"ENHANCEMENT_FAILED",
           [NSString stringWithFormat:@"Enhancement failed: %@", reason],
           nil);
  } @catch (...) {
    // A C++ exception (std::bad_alloc, Ort::Exception ...) is not an NSException.
    reject(@"ENHANCEMENT_FAILED", @"Enhancement failed: unexpected native error", nil);
  }
  });
}

- (void)enhancementSetVoiceSample:(NSString *)instanceId
                         bufferId:(NSString *)bufferId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"ENHANCEMENT_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (bufferId == nil || [bufferId length] == 0) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND", @"bufferId is required", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string audioInId = [bufferId UTF8String];

  // Looked up here, on the module queue, in call order: a destroyEnhancement that follows can
  // only defer the engine's free, never make this call fail. The feature mutex covers only the
  // lookup; the call holds this engine's own lock (offline) or its own reference (online).
  std::shared_ptr<sherpaonnx::EnhancementWrapper> offlineRef;
  std::shared_ptr<std::mutex> offlineEngineMutex;
  std::shared_ptr<sherpaonnx::OnlineEnhancementWrapper> onlineRef;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
    auto offlineIt = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
    if (offlineIt != sherpaonnx::enhancement::bridge::g_enhancement_instances.end() &&
        offlineIt->second->wrapper != nullptr) {
      offlineRef = offlineIt->second->wrapper;
      offlineEngineMutex = offlineIt->second->engineMutex;
    } else {
      auto onlineIt = sherpaonnx::enhancement::bridge::g_online_enhancement_instances.find(instanceIdStr);
      if (onlineIt != sherpaonnx::enhancement::bridge::g_online_enhancement_instances.end() &&
          onlineIt->second->wrapper != nullptr) {
        onlineRef = onlineIt->second->wrapper;
      }
    }
  }
  // Behind any run on this instance, off the module queue.
  SherpaOnnxRunInference(@"enhancement", instanceId, ^{

  if (audioInId.find("off_") != 0) {
    reject(@"ENHANCEMENT_BUFFER_KIND_MISMATCH",
           [NSString stringWithFormat:@"Expected offline audio buffer (off_*) for voice sample, got: %@", bufferId],
           nil);
    return;
  }

  int inSampleRate = 0;
  int inNumSamples = 0;
  std::string errCode;
  std::string errMsg;
  if (!pa_get_offline_metadata(audioInId, &inSampleRate, &inNumSamples, &errCode, &errMsg)) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND",
           [NSString stringWithFormat:@"Offline audio buffer not found: %@", bufferId],
           nil);
    return;
  }
  if (inSampleRate <= 0 || inNumSamples <= 0) {
    reject(@"ENHANCEMENT_BUFFER_EMPTY",
           [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", bufferId],
           nil);
    return;
  }

  PaOfflineSampleView pcmView;
  std::string pcmErrCode;
  std::string pcmErrMsg;
  if (!pa_acquire_offline_sample_view(audioInId, -1, -1, &pcmView, &pcmErrCode, &pcmErrMsg) ||
      pcmView.count == 0 || pcmView.data == nullptr) {
    reject(@"ENHANCEMENT_BUFFER_EMPTY",
           [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", bufferId],
           nil);
    return;
  }
  const int inputSr = pcmView.sampleRate;

  sherpaonnx::SetVoiceSampleResult setResult;
  std::string setProvider = "cpu";
  bool found = false;
  if (offlineRef != nullptr) {
    found = true;
    std::lock_guard<std::mutex> engineLock(*offlineEngineMutex);
    setResult = offlineRef->setVoiceSample(
        pcmView.data, static_cast<int32_t>(pcmView.count), inputSr);
    setProvider = offlineRef->executionProvider();
  } else if (onlineRef != nullptr) {
    found = true;
    setResult = onlineRef->setVoiceSample(
        pcmView.data, static_cast<int32_t>(pcmView.count), inputSr);
    setProvider = onlineRef->executionProvider();
  }

  if (!found) {
    reject(@"ENHANCEMENT_INVALID_ARGUMENT", @"Enhancement instance not found", nil);
    return;
  }
  if (!setResult.success) {
    NSString *message = setResult.error.empty()
      ? @"Failed to set VoxLock voice sample"
      : [NSString stringWithUTF8String:setResult.error.c_str()];
    if (setResult.outOfMemory) {
      reject(kOfflineOomCode, message, nil);
      return;
    }
    // A provider failure (errorCode) keeps its code, an engine failure is ENHANCEMENT_FAILED,
    // else the sample was rejected.
    SherpaRejectRun(reject,
                    setResult.engineFailed ? @"ENHANCEMENT_FAILED" : @"ENHANCEMENT_INVALID_ARGUMENT",
                    setResult.errorCode, message, setProvider);
    return;
  }
  resolve(nil);
  });
}

- (void)getEnhancementSampleRate:(NSString *)instanceId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"ENHANCEMENT_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  std::string instanceIdStr = [instanceId UTF8String];

  std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
  auto offlineIt = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
  if (offlineIt != sherpaonnx::enhancement::bridge::g_enhancement_instances.end() &&
      offlineIt->second->wrapper != nullptr) {
    resolve(@(offlineIt->second->wrapper->getSampleRate()));
    return;
  }

  auto onlineIt = sherpaonnx::enhancement::bridge::g_online_enhancement_instances.find(instanceIdStr);
  if (onlineIt != sherpaonnx::enhancement::bridge::g_online_enhancement_instances.end() &&
      onlineIt->second->wrapper != nullptr) {
    resolve(@(onlineIt->second->wrapper->getSampleRate()));
    return;
  }

  reject(@"ENHANCEMENT_INVALID_ARGUMENT", @"Enhancement instance not found", nil);
  return;
}

- (void)destroyEnhancement:(NSString *)instanceId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"enhancement", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    resolve(nil);
    return;
  }
  const std::string instanceIdStr = [instanceId UTF8String];
  StopActiveEnhancementLivePipeline(instanceIdStr);
  std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
  auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
  if (it != sherpaonnx::enhancement::bridge::g_enhancement_instances.end() && it->second->wrapper != nullptr) {
    // Drop the map's reference only: a run in progress holds its own, and the engine is
    // released when the last reference goes (the wrapper's destructor releases it).
    sherpaonnx::enhancement::bridge::g_enhancement_instances.erase(it);
  }
  resolve(nil);
    });
}

- (void)startEnhancementOfflineLivePipeline:(NSString *)instanceId
                        audioInLiveBufferId:(NSString *)audioInLiveBufferId
                       audioOutLiveBufferId:(NSString *)audioOutLiveBufferId
                                    options:(JS::NativeSherpaOnnx::SpecStartEnhancementOfflineLivePipelineOptions &)options
                                    resolve:(RCTPromiseResolveBlock)resolve
                                     reject:(RCTPromiseRejectBlock)reject
{
  // The codegen options struct only lives for the duration of this call, so
  // copy every field into an owned local before the block runs on another queue.
  NSString *attachedSegmentationEngineId = options.attachedSegmentationEngineId();
  NSString *segmentLiveBufferId = options.segmentLiveBufferId();

  SherpaOnnxRunPipelineStart(@"enhancement", @"PIPELINE_FAILED", reject, ^{
  if (!instanceId || !audioInLiveBufferId || !audioOutLiveBufferId) {
    reject(@"ENHANCEMENT_FAILED", @"Missing required buffer IDs", nil);
    return;
  }
  if (!attachedSegmentationEngineId || !segmentLiveBufferId) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"Missing attachedSegmentationEngineId or segmentLiveBufferId", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  bool hasInstance = false;
  {
    std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
    auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
    hasInstance = it != sherpaonnx::enhancement::bridge::g_enhancement_instances.end() &&
                  it->second->wrapper != nullptr;
  }
  if (!hasInstance) {
    reject(@"ENHANCEMENT_INVALID_ARGUMENT", @"Enhancement instance not found", nil);
    return;
  }

  std::string audioInId = [audioInLiveBufferId UTF8String];
  std::string audioOutId = [audioOutLiveBufferId UTF8String];
  std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
  std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];

  // Buffers, in one shared check (lookup, moved, kind, state, rate; no cursor: the worker reads
  // committed segments). In-roles first: audio in, segment in, audio out; in and out record, the
  // out runs at the input's rate (the worker writes each segment at the input's rate).
  BufSpec audioOut{sobuf::BufKind::LiveAudio, sobuf::Role::Out, sobuf::Need::Recording};
  audioOut.rateOf = 0;
  const BufSpec specs[] = {
    {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording},
    {sobuf::BufKind::LiveSeg, sobuf::Role::In, sobuf::Need::Any},
    audioOut,
  };
  const std::string ids[] = {audioInId, segmentBufferIdStr, audioOutId};
  StartLease lease;
  if (SoRejectIfFailed(
          buf_acquire_start(so_start_codes::kEnhancement, specs, ids, 3, &lease),
          reject)) {
    return;
  }

  NSString *uuidString = [[NSUUID UUID] UUIDString];
  std::string pipelineId = "live_offline_enh_" + std::string([uuidString UTF8String]);

  StopActiveEnhancementLivePipeline(instanceIdStr);

  auto worker = std::make_shared<EnhancementOfflineLivePipelineWorker>(
    pipelineId,
    attachedEngineIdStr,
    lease.liveAudio(0),
    segmentBufferIdStr,
    lease.liveAudio(2),
    instanceIdStr
  );

  {
    std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
    auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
    if (it != sherpaonnx::enhancement::bridge::g_enhancement_instances.end()) {
      it->second->activeLivePipelineId = pipelineId;
    }
  }

  try {
    // A start() that throws leaves no registered pipeline behind.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
  } catch (...) {
    // Nor an active pipeline id on the instance.
    std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
    auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(instanceIdStr);
    if (it != sherpaonnx::enhancement::bridge::g_enhancement_instances.end() &&
        it->second->activeLivePipelineId == pipelineId) {
      it->second->activeLivePipelineId.clear();
    }
    throw;
  }

  resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] });
  });
}

@end