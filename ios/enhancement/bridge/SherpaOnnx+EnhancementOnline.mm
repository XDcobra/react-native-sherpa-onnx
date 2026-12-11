#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"

#include "PaLiveEntry.h"
#include "AudioRegistry.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../EnhancementPipelineWorker.h"
#include "sherpa-onnx-enhancement-wrapper.h"
#include "../core/EnhancementBridgeState.h"

#include <memory>
#include <mutex>
#include <string>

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
      reject(@"ENHANCEMENT_FAILED",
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
    reject(@"ENHANCEMENT_PIPELINE_BUFFER_NOT_FOUND", @"inputBufferId and outputBufferId are required", nil);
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

  std::shared_ptr<PaLiveEntry> inputEntry;
  std::shared_ptr<PaLiveEntry> outputEntry;
  {
    std::lock_guard<std::mutex> paLock(g_pa_mutex);

    auto inIt = g_pa_live.find(inputIdStr);
    if (inIt == g_pa_live.end()) {
      if (g_pa_invalidated_live_ids.find(inputIdStr) != g_pa_invalidated_live_ids.end()) {
        reject(@"AUDIO_BUFFER_INVALIDATED",
               [NSString stringWithFormat:@"Input live buffer %@ was moved into an offline buffer and is no longer valid", inputBufferId],
               nil);
      } else {
        reject(@"ENHANCEMENT_PIPELINE_BUFFER_NOT_FOUND",
               [NSString stringWithFormat:@"Input live buffer not found: %@", inputBufferId],
               nil);
      }
      return;
    }
    inputEntry = inIt->second;

    auto outIt = g_pa_live.find(outputIdStr);
    if (outIt == g_pa_live.end()) {
      if (g_pa_invalidated_live_ids.find(outputIdStr) != g_pa_invalidated_live_ids.end()) {
        reject(@"AUDIO_BUFFER_INVALIDATED",
               [NSString stringWithFormat:@"Output live buffer %@ was moved into an offline buffer and is no longer valid", outputBufferId],
               nil);
      } else {
        reject(@"ENHANCEMENT_PIPELINE_BUFFER_NOT_FOUND",
               [NSString stringWithFormat:@"Output live buffer not found: %@", outputBufferId],
               nil);
      }
      return;
    }
    outputEntry = outIt->second;
  }

  if (inputEntry->state != PaLiveEntry::RECORDING) {
    reject(@"ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING", @"Input buffer is not in recording state", nil);
    return;
  }
  if (outputEntry->state != PaLiveEntry::RECORDING) {
    reject(@"ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING", @"Output buffer is not in recording state", nil);
    return;
  }

  int modelSr = wrapper->getSampleRate();
  if (inputEntry->sampleRate != modelSr) {
    reject(@"ENHANCEMENT_FAILED",
           [NSString stringWithFormat:@"Input buffer sample rate (%d) does not match model sample rate (%d)",
                                      inputEntry->sampleRate,
                                      modelSr],
           nil);
    return;
  }

  auto worker = std::make_shared<EnhancementPipelineWorker>(wrapper, inputEntry, outputEntry);
  std::string pid = worker->pipelineId;

  {
    std::lock_guard<std::mutex> pipeLock(g_streaming_pipeline_mutex);
    g_streaming_pipelines[pid] = worker;
  }

  try {
    worker->start();
  } catch (const PaBufferInvalidatedError &e) {
    // Moved or released between the lookup above and the worker's cursor.
    {
      std::lock_guard<std::mutex> pipeLock(g_streaming_pipeline_mutex);
      g_streaming_pipelines.erase(pid);
    }
    reject(@"AUDIO_BUFFER_INVALIDATED",
           [NSString stringWithUTF8String:e.what()] ?: @"Input live buffer is invalidated", nil);
    return;
  }
  so_start_streaming_pipeline_completion_watcher(self, pid, worker);

  resolve(@{
    @"pipelineId": [NSString stringWithUTF8String:pid.c_str()],
  });
  });
}

@end