#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "OfflineRunCodes.h"
#include "SoReject.h"
#include "sherpa-onnx-enhancement-init.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "../core/EnhancementBridgeState.h"
#include "init/SoEngineRegistry.h"
#include "../EnhancementOfflineLivePipelineWorker.h"
#include "SegmentRegistry.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"

#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

using OfflineLease = sherpaonnx::SoEngineLease<sherpaonnx::EnhancementWrapper>;
using OnlineLease = sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper>;

std::string EnhancementInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

/** Rejects with the code of `error` (the enhancement code row of the shared C++). */
void RejectEnhancement(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kEnhancementCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

/** The lease of `iid` on the offline engine, or none after rejecting ENHANCEMENT_INVALID_ARGUMENT / ENHANCEMENT_INSTANCE_NOT_FOUND. */
OfflineLease AcquireOfflineOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  OfflineLease lease = sherpaonnx::enhancement::bridge::g_enhancement_engines.acquire(iid, &status);
  if (!lease) RejectEnhancement(reject, sherpaonnx::SoRegistryError(status, "enhancement", iid));
  return lease;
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
  // The instance first (blank id, no usable engine: coded), then the buffers. Leased here, on the
  // module queue, in call order: a re-init that follows waits for the run (or answers busy), a
  // destroy resolves at once and the engine is released when the run ends.
  OfflineLease lease = AcquireOfflineOrReject(EnhancementInstanceIdOf(instanceId), reject);
  if (!lease) return;
  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND", @"audioInBufferId is required", nil);
    return;
  }
  if (audioOutBufferId == nil || [audioOutBufferId length] == 0) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND", @"audioOutBufferId is required", nil);
    return;
  }

  std::string audioInId = [audioInBufferId UTF8String];
  std::string audioOutId = [audioOutBufferId UTF8String];
  auto engine = std::make_shared<OfflineLease>(std::move(lease));
  SherpaOnnxRunInference(@"enhancement", instanceId, ^{

  // The one order of the offline runs (common/OfflineRunCodes.h): the input (kind, existence,
  // not empty), then the output (an empty in-memory offline buffer).
  @try {
    PaOfflineSampleView pcmView;
    if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kEnhancement, audioInId, -1, -1,
                                                  &pcmView),
                         reject)) {
      return;
    }
    if (SoRejectIfFailed(so_check_offline_audio_out(so_offline_run::kEnhancement, audioOutId, true),
                         reject)) {
      return;
    }
    const int inputSr = pcmView.sampleRate;

    RCTLogInfo(
      @"[Enhancement] input view: bufferId=%@ inputSr=%d inputSamplesSize=%zu outBufferId=%@",
      audioInBufferId,
      inputSr,
      pcmView.count,
      audioOutBufferId
    );

    // The wrapper serializes the runs of its engine.
    sherpaonnx::EnhancedAudioResult enhancedResult =
        (*engine)->runSamples(pcmView.data, static_cast<int32_t>(pcmView.count), inputSr);
    const std::string runProvider = (*engine)->executionProvider();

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
  // The instance first (blank id, no usable engine: coded): the offline engine of the id, else the
  // streaming one. Leased here, on the module queue, in call order: a re-init that follows waits for
  // the call, a destroy resolves at once and the engine is released when the call ends.
  const std::string iid = EnhancementInstanceIdOf(instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  auto offline = std::make_shared<OfflineLease>(
      sherpaonnx::enhancement::bridge::g_enhancement_engines.acquire(iid, &status));
  auto online = std::make_shared<OnlineLease>();
  if (!*offline) {
    sherpaonnx::SoRegistryStatus onlineStatus = sherpaonnx::SoRegistryStatus::kOk;
    *online = sherpaonnx::enhancement::bridge::g_online_enhancement_engines.acquire(iid, &onlineStatus);
    if (!*online) {
      RejectEnhancement(reject, sherpaonnx::SoRegistryError(status, "enhancement", iid));
      return;
    }
  }
  if (bufferId == nil || [bufferId length] == 0) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND", @"bufferId is required", nil);
    return;
  }
  std::string audioInId = [bufferId UTF8String];

  // Behind any run on this instance, off the module queue.
  SherpaOnnxRunInference(@"enhancement", instanceId, ^{
  PaOfflineSampleView pcmView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kEnhancement, audioInId, -1, -1,
                                                &pcmView),
                       reject)) {
    return;
  }
  const int inputSr = pcmView.sampleRate;

  sherpaonnx::SetVoiceSampleResult setResult;
  std::string setProvider = "cpu";
  if (*offline) {
    setResult = (*offline)->setVoiceSample(pcmView.data, static_cast<int32_t>(pcmView.count), inputSr);
    setProvider = (*offline)->executionProvider();
  } else {
    setResult = (*online)->setVoiceSample(pcmView.data, static_cast<int32_t>(pcmView.count), inputSr);
    setProvider = (*online)->executionProvider();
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
  // The offline engine of the id, else the streaming one; coded when it is neither.
  const std::string iid = EnhancementInstanceIdOf(instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  OfflineLease offline = sherpaonnx::enhancement::bridge::g_enhancement_engines.acquire(iid, &status);
  if (offline) {
    resolve(@(offline->getSampleRate()));
    return;
  }
  OnlineLease online = sherpaonnx::enhancement::bridge::g_online_enhancement_engines.acquire(iid);
  if (online) {
    resolve(@(online->getSampleRate()));
    return;
  }
  RejectEnhancement(reject, sherpaonnx::SoRegistryError(status, "enhancement", iid));
}

- (void)destroyEnhancement:(NSString *)instanceId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"enhancement", ^{
  // Deferred-free: the id is gone at once (a new use is ENHANCEMENT_INSTANCE_NOT_FOUND), the live
  // pipeline stops, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is ENHANCEMENT_INVALID_ARGUMENT.
  const std::string iid = EnhancementInstanceIdOf(instanceId);
  const sherpaonnx::SoRegistryStatus status = sherpaonnx::enhancement::bridge::g_enhancement_engines.remove(
      iid, [&] { sherpaonnx::enhancement::bridge::EnhancementOfflinePipelines().stopActive(iid); });
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    RejectEnhancement(reject, sherpaonnx::SoRegistryError(status, "enhancement", iid));
    return;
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
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run
  // of the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce
  // step) and the engine is released when it ended.
  const std::string instanceIdStr = EnhancementInstanceIdOf(instanceId);
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  auto reservation = sherpaonnx::enhancement::bridge::EnhancementOfflinePipelines().reserve(instanceIdStr);
  OfflineLease engine = AcquireOfflineOrReject(instanceIdStr, reject);
  if (!engine) return;
  if (attachedSegmentationEngineId.length == 0 || segmentLiveBufferId.length == 0) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"Missing attachedSegmentationEngineId or segmentLiveBufferId", nil);
    return;
  }

  std::string audioInId = audioInLiveBufferId ? [audioInLiveBufferId UTF8String] : "";
  std::string audioOutId = audioOutLiveBufferId ? [audioOutLiveBufferId UTF8String] : "";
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

  if (!sherpaonnx::enhancement::bridge::EnhancementOfflinePipelines().replaceActive(instanceIdStr)) {
    // The old pipeline still runs after the wait: do not run a second one on the same engine.
    reject(@"ENHANCEMENT_PIPELINE_ALREADY_RUNNING",
           [NSString stringWithFormat:@"Enhancement pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
           nil);
    return;
  }

  auto worker = std::make_shared<EnhancementOfflineLivePipelineWorker>(
    pipelineId,
    attachedEngineIdStr,
    lease.liveAudio(0),
    segmentBufferIdStr,
    lease.liveAudio(2),
    std::move(engine)
  );

  // A start() that throws leaves no registered pipeline behind.
  so_register_and_start_streaming_pipeline(self, pipelineId, worker);
  if (!reservation.commit(pipelineId)) {
    // A destroy or re-init of the id ran since the start began and may have missed the worker.
    so_stop_pipeline_for_replace(pipelineId, worker);
    RejectEnhancement(reject, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "enhancement", instanceIdStr));
    return;
  }

  resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] });
  });
}

@end