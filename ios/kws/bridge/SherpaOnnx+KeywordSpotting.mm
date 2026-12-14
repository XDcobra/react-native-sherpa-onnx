#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import <React/RCTLog.h>

#include "PaLiveEntry.h"
#include "AudioRegistry.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "TextRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "sherpa-onnx-kws-init-defaults.h"
#include "sherpa-onnx-kws-engine-wrapper.h"
#include "../pipeline/KwsStreamingPipelineWorker.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

std::unordered_map<std::string, std::unique_ptr<sherpaonnx::KwsEngineWrapper>>
    g_kws_instances;
std::unordered_map<std::string, std::string> g_kws_instance_to_pipeline;
std::mutex g_kws_mutex;

std::string NormalizeCreateStreamKeywords(const std::string &raw) {
  if (raw.empty()) {
    return "";
  }
  std::vector<std::string> lines;
  std::istringstream is(raw);
  std::string line;
  while (std::getline(is, line)) {
    const auto start = line.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) {
      continue;
    }
    const auto end = line.find_last_not_of(" \t\r\n");
    lines.push_back(line.substr(start, end - start + 1));
  }
  if (lines.empty()) {
    return "";
  }
  std::ostringstream joined;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i > 0) {
      joined << '/';
    }
    joined << lines[i];
  }
  return joined.str();
}

bool ReadRequiredPath(
    NSString *value,
    const char *name,
    std::string &output,
    RCTPromiseRejectBlock reject) {
  if (value == nil || [value length] == 0) {
    reject(@"KWS_INIT_FAILED",
           [NSString stringWithFormat:@"%s path is required", name], nil);
    return false;
  }
  output = [value UTF8String];
  return true;
}

sherpaonnx::KwsEngineWrapper *GetKwsInstance(NSString *instanceId) {
  if (instanceId == nil || [instanceId length] == 0) {
    return nullptr;
  }
  const std::string key = [instanceId UTF8String];
  std::lock_guard<std::mutex> lock(g_kws_mutex);
  auto it = g_kws_instances.find(key);
  return (it != g_kws_instances.end() && it->second != nullptr)
      ? it->second.get()
      : nullptr;
}

}  // namespace

@implementation SherpaOnnx (KeywordSpotting)

- (void)initializeKws:(NSString *)instanceId
                          options:(JS::NativeSherpaOnnx::KwsInitBridgeOptions &)options
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
    // The codegen options struct only lives for the duration of this call, so
    // copy every field into an owned local before the block runs on another queue.
    NSString *encoderValue = options.encoder();
    NSString *decoderValue = options.decoder();
    NSString *joinerValue = options.joiner();
    NSString *tokensValue = options.tokens();
    NSString *keywordsValue = options.keywords();
    const auto keywordsScore = options.keywordsScore();
    const auto keywordsThreshold = options.keywordsThreshold();
    const auto numTrailingBlanks = options.numTrailingBlanks();
    const auto maxActivePaths = options.maxActivePaths();
    const auto numThreads = options.numThreads();
    const auto debug = options.debug();
    NSString *providerValue = options.provider();

    SherpaOnnxRunModelLifecycle(@"kws", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"KWS_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  std::string encoder;
  std::string decoder;
  std::string joiner;
  std::string tokens;
  std::string keywords;
  if (!ReadRequiredPath(encoderValue, "encoder", encoder, reject) ||
      !ReadRequiredPath(decoderValue, "decoder", decoder, reject) ||
      !ReadRequiredPath(joinerValue, "joiner", joiner, reject) ||
      !ReadRequiredPath(tokensValue, "tokens", tokens, reject) ||
      !ReadRequiredPath(keywordsValue, "keywords", keywords, reject)) {
    return;
  }

  const std::string key = [instanceId UTF8String];
  try {
    // The model load below takes seconds; g_kws_mutex is held only for the lookup before
    // and the insert after it, so other instances stay reachable.
    {
      std::lock_guard<std::mutex> lock(g_kws_mutex);
      if (g_kws_instances.find(key) != g_kws_instances.end()) {
        reject(@"KWS_INIT_FAILED",
               [NSString stringWithFormat:
                   @"Keyword spotting instance already exists: %@", instanceId],
               nil);
        return;
      }
    }

    auto wrapper = std::make_unique<sherpaonnx::KwsEngineWrapper>();
    // Only what the caller set goes down; the shared C++ applies every default
    // (sherpa-onnx-kws-init-defaults.h).
    sherpaonnx::KwsInitRequest request;
    request.keywordsScore = keywordsScore;
    request.keywordsThreshold = keywordsThreshold;
    request.numTrailingBlanks = numTrailingBlanks;
    request.maxActivePaths = maxActivePaths;
    request.numThreads = numThreads;
    if (providerValue != nil) request.provider = std::string([providerValue UTF8String]);
    request.debug = debug;
    const auto result = wrapper->initialize(encoder, decoder, joiner, tokens, keywords, request);
    if (!result.success) {
      NSString *message = [NSString stringWithUTF8String:result.error.c_str()];
      if (result.outOfMemory) {
        SherpaRejectOutOfMemory(reject, @"KWS_OUT_OF_MEMORY", message, result.providerReport);
      } else {
        SherpaRejectInit(reject, @"KWS_INIT_FAILED", message, result.providerReport);
      }
      return;
    }

    {
      std::lock_guard<std::mutex> lock(g_kws_mutex);
      if (g_kws_instances.find(key) != g_kws_instances.end()) {
        wrapper->unload();
        reject(@"KWS_INIT_FAILED",
               [NSString stringWithFormat:
                   @"Keyword spotting instance already exists: %@", instanceId],
               nil);
        return;
      }
      g_kws_instances.emplace(key, std::move(wrapper));
    }
    RCTLogInfo(@"[SherpaOnnx:kws] initialized instanceId=%@", instanceId);
    resolve(@{
      @"success" : @YES,
      @"executionProvider" : SherpaExecutionProviderString(result.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(result.providerReport),
    });
  } catch (const std::exception &e) {
    reject(@"KWS_INIT_FAILED", [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"KWS_INIT_FAILED", @"Unknown keyword spotting init error", nil);
  }
    });
}

- (void)startKwsPipeline:(NSString *)instanceId
                 audioInLiveBufferId:(NSString *)audioInLiveBufferId
                textOutLiveBufferId:(NSString *)textOutLiveBufferId
                           chunkSize:(NSNumber *)chunkSize
                            keywords:(NSString *)keywords
                             resolve:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineStart(@"kws", @"KWS_INTERNAL_ERROR", reject, ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"KWS_PIPELINE_INSTANCE_NOT_FOUND",
           @"Keyword spotting instance not found", nil);
    return;
  }
  if (audioInLiveBufferId == nil || [audioInLiveBufferId length] == 0) {
    reject(@"KWS_BUFFER_NOT_FOUND",
           @"Input live audio buffer id is required", nil);
    return;
  }
  if (textOutLiveBufferId == nil || [textOutLiveBufferId length] == 0) {
    reject(@"KWS_BUFFER_NOT_FOUND",
           @"Output live text buffer id is required", nil);
    return;
  }

  const std::string instanceKey = [instanceId UTF8String];
  const std::string inputBufferKey = [audioInLiveBufferId UTF8String];
  const std::string outputBufferKey = [textOutLiveBufferId UTF8String];

  sherpaonnx::KwsEngineWrapper *wrapper = GetKwsInstance(instanceId);
  if (!wrapper) {
    reject(@"KWS_PIPELINE_INSTANCE_NOT_FOUND",
           @"Keyword spotting instance not found", nil);
    return;
  }

  // A rate of 0 must not turn into "any rate" in the check below.
  const int modelSampleRate = wrapper->getSampleRate();
  if (modelSampleRate <= 0) {
    reject(@"KWS_PIPELINE_INSTANCE_NOT_FOUND",
           @"Keyword spotting instance not found", nil);
    return;
  }

  // The raw request goes to the shared rule (unset or <= 0 gives the default, a fractional or
  // too large value is rejected), before any buffer is acquired.
  int32_t resolvedChunkSize = 0;
  if (!sherpaonnx::ResolveKwsChunkSize(chunkSize != nil ? [chunkSize doubleValue] : 0,
                                       modelSampleRate, &resolvedChunkSize)) {
    reject(@"KWS_INVALID_ARGUMENT",
           [NSString stringWithUTF8String:sherpaonnx::StreamingChunkSizeMessage(modelSampleRate).c_str()],
           nil);
    return;
  }
  const int safeChunkSize = resolvedChunkSize;

  // Buffers, in one shared check (lookup, moved, kind, state, rate) that also opens the input
  // cursor. It holds no lock when it returns, so the reject below runs under none.
  const BufSpec specs[] = {
      {sobuf::BufKind::LiveAudio, sobuf::Role::In, sobuf::Need::Recording,
       {modelSampleRate, 0}, /*openCursor=*/true},
      {sobuf::BufKind::LiveText, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {inputBufferKey, outputBufferKey};
  StartLease lease;
  if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kKws, specs, ids, 2, &lease), reject)) {
    return;
  }

  // Busy, after the buffers: a running pipeline rejects, a finished one is dropped.
  std::string existingPipelineId;
  {
    std::lock_guard<std::mutex> lock(g_kws_mutex);
    auto pit = g_kws_instance_to_pipeline.find(instanceKey);
    if (pit != g_kws_instance_to_pipeline.end()) {
      existingPipelineId = pit->second;
    }
  }

  if (!existingPipelineId.empty()) {
    std::shared_ptr<StreamingPipelineWorker> staleWorker;
    bool alreadyRunning = false;
    {
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      auto it = g_streaming_pipelines.find(existingPipelineId);
      if (it != g_streaming_pipelines.end()) {
        if (it->second && it->second->isRunning()) {
          alreadyRunning = true;
        } else {
          staleWorker = it->second;
          g_streaming_pipelines.erase(it);
        }
      }
    }
    // The reject runs after the lock is gone: its callback may re-enter the module.
    if (alreadyRunning) {
      reject(@"KWS_PIPELINE_ALREADY_RUNNING",
             [NSString stringWithFormat:
                 @"Keyword spotting pipeline already running for instance %@",
                 instanceId],
             nil);
      return;
    }
    if (staleWorker) {
      so_record_stopped_streaming_pipeline(existingPipelineId, staleWorker);
      staleWorker->release();
    }
    std::lock_guard<std::mutex> lock(g_kws_mutex);
    g_kws_instance_to_pipeline.erase(instanceKey);
  }

  const std::string keywordsOverride = NormalizeCreateStreamKeywords(
      keywords != nil ? std::string([keywords UTF8String]) : "");
  const std::string streamId =
      std::string("kws_pipeline_stream_") +
      std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count());

  bool streamCreated = false;
  try {
    streamCreated = wrapper->createStream(streamId, keywordsOverride);
  } catch (const std::bad_alloc &e) {
    // createStream rethrows a failed allocation instead of reporting it as bad keywords.
    reject(@"KWS_OUT_OF_MEMORY",
           [NSString stringWithFormat:@"Not enough memory to create the keyword stream: %s", e.what()],
           nil);
    return;
  }
  if (!streamCreated) {
    reject(
        @"PIPELINE_FAILED",
        @"Keyword stream creation failed: keywords could not be encoded against this model's tokens.txt. "
         "Omit keywords to use the engine keywords file, or pass only in-vocabulary tokens.",
        nil);
    return;
  }

  // Set once the worker's thread runs: from then on the worker owns the stream and the cursor.
  std::shared_ptr<StreamingPipelineWorker> startedWorker;
  auto stopStartedWorker = [&]() {
    // A worker that runs but cannot be watched: stop it and let its own cleanup free the stream
    // and the cursor (releasing the stream here would free it under a running thread).
    if (!startedWorker) return;
    try {
      startedWorker->stop();
      so_record_stopped_streaming_pipeline(startedWorker->pipelineId, startedWorker);
    } catch (...) {
    }
    so_drop_streaming_pipeline(startedWorker->pipelineId, startedWorker);
    std::lock_guard<std::mutex> lock(g_kws_mutex);
    auto it = g_kws_instance_to_pipeline.find(instanceKey);
    if (it != g_kws_instance_to_pipeline.end() && it->second == startedWorker->pipelineId) {
      g_kws_instance_to_pipeline.erase(it);
    }
  };

  try {
    auto worker = std::make_shared<KwsStreamingPipelineWorker>(
        wrapper, streamId, lease.liveAudio(0), lease.cursor(0), lease.liveText(1),
        safeChunkSize);
    // The worker owns the cursor from here on (it releases it even if it never runs).
    lease.claimCursor(0);

    {
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      g_streaming_pipelines[worker->pipelineId] = worker;
    }
    try {
      worker->start();
    } catch (...) {
      // A worker that did not start leaves no pipeline behind.
      std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
      g_streaming_pipelines.erase(worker->pipelineId);
      throw;
    }
    startedWorker = worker;
    so_start_streaming_pipeline_completion_watcher(
        self, worker->pipelineId, worker);

    {
      std::lock_guard<std::mutex> lock(g_kws_mutex);
      g_kws_instance_to_pipeline[instanceKey] = worker->pipelineId;
    }

    // Mirror Android: clear instance→pipeline when the worker finishes naturally
    // (completion watcher only removes the registry entry, not this map).
    const std::string pipelineIdCopy = worker->pipelineId;
    std::thread([instanceKey, pipelineIdCopy, worker]() {
      using namespace std::chrono_literals;
      while (worker->isRunning()) {
        std::this_thread::sleep_for(20ms);
      }
      std::lock_guard<std::mutex> lock(g_kws_mutex);
      auto it = g_kws_instance_to_pipeline.find(instanceKey);
      if (it != g_kws_instance_to_pipeline.end() &&
          it->second == pipelineIdCopy) {
        g_kws_instance_to_pipeline.erase(it);
      }
    }).detach();

    RCTLogInfo(@"[SherpaOnnx:kws] pipeline start instanceId=%@ pipelineId=%@",
               instanceId,
               [NSString stringWithUTF8String:worker->pipelineId.c_str()]);
    resolve(@{
      @"pipelineId" :
          [NSString stringWithUTF8String:worker->pipelineId.c_str()]
    });
  } catch (const std::exception &e) {
    if (startedWorker) stopStartedWorker(); else wrapper->releaseStream(streamId);
    reject(@"PIPELINE_FAILED",
           [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    if (startedWorker) stopStartedWorker(); else wrapper->releaseStream(streamId);
    reject(@"PIPELINE_FAILED",
           @"Failed to start keyword spotting pipeline", nil);
  }
  });
}

- (void)destroyKws:(NSString *)instanceId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"kws", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    resolve(nil);
    return;
  }

  try {
    const std::string key = [instanceId UTF8String];
    std::string pipelineId;
    {
      std::lock_guard<std::mutex> lock(g_kws_mutex);
      auto pit = g_kws_instance_to_pipeline.find(key);
      if (pit != g_kws_instance_to_pipeline.end()) {
        pipelineId = pit->second;
      }
    }

    if (!pipelineId.empty()) {
      std::shared_ptr<StreamingPipelineWorker> worker;
      {
        std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
        auto wit = g_streaming_pipelines.find(pipelineId);
        if (wit != g_streaming_pipelines.end()) {
          worker = wit->second;
        }
      }
      if (worker) {
        worker->stop();
        so_record_stopped_streaming_pipeline(pipelineId, worker);
        so_drop_streaming_pipeline(pipelineId, worker);
      }
    }

    std::lock_guard<std::mutex> lock(g_kws_mutex);
    auto it = g_kws_instances.find(key);
    if (it != g_kws_instances.end()) {
      it->second->unload();
      g_kws_instances.erase(it);
    }
    g_kws_instance_to_pipeline.erase(key);
    RCTLogInfo(@"[SherpaOnnx:kws] unloaded instanceId=%@", instanceId);
    resolve(nil);
  } catch (const std::exception &e) {
    reject(@"KWS_INTERNAL_ERROR", [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"KWS_INTERNAL_ERROR", @"Unknown keyword spotting unload error", nil);
  }
    });
}

@end
