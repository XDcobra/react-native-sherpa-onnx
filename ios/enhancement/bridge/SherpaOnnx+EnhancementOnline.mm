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
#include "sherpa-onnx-enhancement-wrapper.h"
#include "../core/EnhancementBridgeState.h"

#include <memory>
#include <mutex>
#include <string>

namespace {
/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
SoInstancePipelines &EnhancementOnlinePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}
}  // namespace

@implementation SherpaOnnx (Enhancement)

- (void)destroyStreamingEnhancement:(NSString *)instanceId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"streamingEnhancement", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    resolve(nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::lock_guard<std::mutex> lock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
  auto it = sherpaonnx::enhancement::bridge::g_online_enhancement_instances.find(instanceIdStr);
  if (it != sherpaonnx::enhancement::bridge::g_online_enhancement_instances.end() && it->second->wrapper != nullptr) {
    if (it->second->wrapper.use_count() > 1) {
      reject(@"ENHANCEMENT_DESTROY_FAILED",
             @"Online enhancement instance is currently used by an active streaming pipeline",
             nil);
      return;
    }
    it->second->wrapper->release();
    sherpaonnx::enhancement::bridge::g_online_enhancement_instances.erase(it);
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"ENHANCEMENT_FAILED", @"instanceId is required", nil);
    return;
  }
  if (inputBufferId == nil || [inputBufferId length] == 0 ||
      outputBufferId == nil || [outputBufferId length] == 0) {
    reject(@"ENHANCEMENT_BUFFER_NOT_FOUND", @"inputBufferId and outputBufferId are required", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string inputIdStr = [inputBufferId UTF8String];
  std::string outputIdStr = [outputBufferId UTF8String];

  std::shared_ptr<sherpaonnx::OnlineEnhancementWrapper> wrapper;
  {
    std::lock_guard<std::mutex> enhLock(sherpaonnx::enhancement::bridge::g_enhancement_mutex);
    auto enhIt = sherpaonnx::enhancement::bridge::g_online_enhancement_instances.find(instanceIdStr);
    if (enhIt == sherpaonnx::enhancement::bridge::g_online_enhancement_instances.end() || !enhIt->second->wrapper) {
      reject(@"ENHANCEMENT_FAILED", @"Online enhancement instance not found", nil);
      return;
    }
    wrapper = enhIt->second->wrapper;
  }
  // A rate of 0 must not turn into "any rate" in the check below.
  const int denoiserSampleRate = wrapper->getSampleRate();
  if (denoiserSampleRate <= 0) {
    reject(@"ENHANCEMENT_FAILED", @"Online enhancement instance not found", nil);
    return;
  }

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

  if (!EnhancementOnlinePipelines().stopActive(instanceIdStr)) {
    // The old pipeline still runs after the wait: do not run a second one on the same engine.
    reject(@"ENHANCEMENT_PIPELINE_ALREADY_RUNNING",
           [NSString stringWithFormat:@"Enhancement pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
           nil);
    return;
  }
  auto worker = std::make_shared<EnhancementPipelineWorker>(
      wrapper, lease.liveAudio(0), lease.cursor(0), lease.liveAudio(1));
  // The worker owns the cursor from here on (it releases it even if it never runs).
  lease.claimCursor(0);
  std::string pid = worker->pipelineId;

  {
    std::lock_guard<std::mutex> pipeLock(g_streaming_pipeline_mutex);
    g_streaming_pipelines[pid] = worker;
  }

  try {
    worker->start();
  } catch (...) {
    // A worker that did not start leaves no pipeline behind.
    std::lock_guard<std::mutex> pipeLock(g_streaming_pipeline_mutex);
    g_streaming_pipelines.erase(pid);
    throw;
  }
  so_start_streaming_pipeline_completion_watcher(self, pid, worker);
  EnhancementOnlinePipelines().track(instanceIdStr, pid);

  resolve(@{
    @"pipelineId": [NSString stringWithUTF8String:pid.c_str()],
  });
  });
}

@end