#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"

#include "PaLiveEntry.h"
#include "AudioRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../EnhancementPipelineWorker.h"
#include "sherpa-onnx-enhancement-init.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "../core/EnhancementBridgeState.h"
#include "init/SoEngineRegistry.h"

#include <memory>
#include <mutex>
#include <string>

namespace {

using OnlineLease = sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper>;

std::string EnhancementInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

/** Rejects with the code of `error` (the enhancement code row of the shared C++). */
void RejectEnhancement(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kEnhancementCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

}  // namespace

@implementation SherpaOnnx (Enhancement)

- (void)destroyStreamingEnhancement:(NSString *)instanceId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"streamingEnhancement", ^{
  // Deferred-free: the id is gone at once (a new use is ENHANCEMENT_INSTANCE_NOT_FOUND), the
  // streaming pipeline stops, and the engine is released when its last running use ends. Never
  // waits, never busy; an unknown id resolves, a blank id is ENHANCEMENT_INVALID_ARGUMENT.
  const std::string iid = EnhancementInstanceIdOf(instanceId);
  const sherpaonnx::SoRegistryStatus status = sherpaonnx::enhancement::bridge::g_online_enhancement_engines.remove(
      iid, [&] { sherpaonnx::enhancement::bridge::EnhancementOnlinePipelines().stopActive(iid); });
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    RejectEnhancement(reject, sherpaonnx::SoRegistryError(status, "enhancement", iid));
    return;
  }
  resolve(nil);
    });
}

- (void)startEnhancementPipeline:(NSString *)instanceId
                   inputBufferId:(NSString *)inputBufferId
                  outputBufferId:(NSString *)outputBufferId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineStart(@"streamingEnhancement", @"PIPELINE_FAILED", reject, ^{
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run
  // of the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce
  // step) and the engine is released when it ended.
  const std::string instanceIdStr = EnhancementInstanceIdOf(instanceId);
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  auto reservation = sherpaonnx::enhancement::bridge::EnhancementOnlinePipelines().reserve(instanceIdStr);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  OnlineLease wrapper = sherpaonnx::enhancement::bridge::g_online_enhancement_engines.acquire(instanceIdStr, &status);
  if (!wrapper) {
    RejectEnhancement(reject, sherpaonnx::SoRegistryError(status, "enhancement", instanceIdStr));
    return;
  }
  if (inputBufferId == nil || [inputBufferId length] == 0 ||
      outputBufferId == nil || [outputBufferId length] == 0) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND", @"inputBufferId and outputBufferId are required", nil);
    return;
  }
  std::string inputIdStr = [inputBufferId UTF8String];
  std::string outputIdStr = [outputBufferId UTF8String];

  // The model's rate, never 0 ("any rate") in the check below.
  const int denoiserSampleRate = wrapper->getSampleRate();

  // Buffers, in one shared check (lookup, moved, state, input rate) that also opens the input
  // cursor. It holds no lock when it returns, so the reject below runs under none.
  const BufSpec specs[] = {
    {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording,
     {denoiserSampleRate, 0}, /*openCursor=*/true},
    {sobuf::BufKind::LiveAudio, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {inputIdStr, outputIdStr};
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kEnhancement, specs, ids, 2, &lease),
                       reject)) {
    return;
  }

  if (!sherpaonnx::enhancement::bridge::EnhancementOnlinePipelines().replaceActive(instanceIdStr)) {
    // The old pipeline still runs after the wait: do not run a second one on the same engine.
    reject(@"ENHANCEMENT_PIPELINE_ALREADY_RUNNING",
           [NSString stringWithFormat:@"Enhancement pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
           nil);
    return;
  }
  auto worker = std::make_shared<EnhancementPipelineWorker>(
      std::move(wrapper), lease.liveAudio(0), lease.cursor(0), lease.liveAudio(1));
  // The worker owns the cursor from here on (it releases it even if it never runs).
  lease.claimCursor(0);
  std::string pid = worker->pipelineId;

  // Registered, started and watched in one step: a watcher that cannot start stops the worker again.
  so_register_and_start_streaming_pipeline(self, pid, worker);
  if (!reservation.commit(pid)) {
    // A destroy or re-init of the id ran since the start began and may have missed the worker.
    so_stop_pipeline_for_replace(pid, worker);
    RejectEnhancement(reject, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "enhancement", instanceIdStr));
    return;
  }

  resolve(@{
    @"pipelineId": [NSString stringWithUTF8String:pid.c_str()],
  });
  });
}

@end