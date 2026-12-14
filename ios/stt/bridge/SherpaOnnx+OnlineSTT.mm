/**
 * SherpaOnnx+OnlineSTT.mm
 *
 * Pipeline-only online STT bridge:
 * - initializeStreamingStt
 * - startSttPipeline (live audio -> live text)
 * - destroyStreamingStt
 */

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
#include "../pipeline/SttPipelineWorker.h"
#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "sherpa-onnx-online-stt-init.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

namespace {
// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): a live pipeline holds one
// for its run; a re-init or destroy of the id stops the pipeline and waits for the lease.
sherpaonnx::SoEngineRegistry<sherpaonnx::OnlineSttWrapper> g_online_stt_engines;
using OnlineSttLease = sherpaonnx::SoEngineLease<sherpaonnx::OnlineSttWrapper>;

std::string OnlineSttInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

/** Rejects with the code of `error` (the STT code row of the shared C++). */
void RejectOnlineStt(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kSttCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

std::unordered_map<std::string, std::string> g_online_stt_instance_to_pipeline;
std::mutex g_online_stt_mutex;

// Stops (joins) and records the live pipeline of an instance, then drops it: the quiesce step of a
// re-init or a destroy, before the engine is released.
void StopOnlineSttPipelineForInstance(const std::string &key) {
  std::string pipelineId;
  {
    std::lock_guard<std::mutex> lock(g_online_stt_mutex);
    auto pit = g_online_stt_instance_to_pipeline.find(key);
    if (pit != g_online_stt_instance_to_pipeline.end()) pipelineId = pit->second;
  }
  if (pipelineId.empty()) return;
  std::shared_ptr<StreamingPipelineWorker> worker;
  {
    std::lock_guard<std::mutex> lock(g_streaming_pipeline_mutex);
    auto wit = g_streaming_pipelines.find(pipelineId);
    if (wit != g_streaming_pipelines.end()) worker = wit->second;
  }
  if (worker) {
    worker->stop();
    so_record_stopped_streaming_pipeline(pipelineId, worker);
    so_drop_streaming_pipeline(pipelineId, worker);
  }
  std::lock_guard<std::mutex> lock(g_online_stt_mutex);
  auto pit = g_online_stt_instance_to_pipeline.find(key);
  if (pit != g_online_stt_instance_to_pipeline.end() && pit->second == pipelineId) {
    g_online_stt_instance_to_pipeline.erase(pit);
  }
}
}  // namespace

@implementation SherpaOnnx (OnlineSTT)

- (void)initializeStreamingStt:(NSString *)instanceId
                               options:(JS::NativeSherpaOnnx::StreamingSttInitBridgeOptions &)options
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const std::string iid = OnlineSttInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of stt/sherpa-onnx-online-stt-init.h,
  // guarded by jest against the codegen spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  const auto putString = [&](const char *key, NSString *value) {
    if (value != nil) optionMap[key] = sherpaonnx::OptionValue::String([value UTF8String]);
  };
  const auto putNumber = [&](const char *key, std::optional<double> value) {
    if (value.has_value()) optionMap[key] = sherpaonnx::OptionValue::Number(*value);
  };
  const auto putBool = [&](const char *key, std::optional<bool> value) {
    if (value.has_value()) optionMap[key] = sherpaonnx::OptionValue::Bool(*value);
  };
  putString("initMode", options.initMode());
  putString("modelDir", options.modelDir());
  putString("modelType", options.modelType());
  putString("quantization", options.quantization());
  putBool("enableEndpoint", options.enableEndpoint());
  putString("decodingMethod", options.decodingMethod());
  putNumber("maxActivePaths", options.maxActivePaths());
  putString("hotwordsFile", options.hotwordsFile());
  putNumber("hotwordsScore", options.hotwordsScore());
  putString("modelingUnit", options.modelingUnit());
  putString("bpeVocab", options.bpeVocab());
  putNumber("numThreads", options.numThreads());
  putString("provider", options.provider());
  putString("ruleFsts", options.ruleFsts());
  putString("ruleFars", options.ruleFars());
  putNumber("dither", options.dither());
  putNumber("blankPenalty", options.blankPenalty());
  putBool("debug", options.debug());
  putBool("rule1MustContainNonSilence", options.rule1MustContainNonSilence());
  putNumber("rule1MinTrailingSilenceMs", options.rule1MinTrailingSilenceMs());
  putNumber("rule1MinUtteranceLengthMs", options.rule1MinUtteranceLengthMs());
  putBool("rule2MustContainNonSilence", options.rule2MustContainNonSilence());
  putNumber("rule2MinTrailingSilenceMs", options.rule2MinTrailingSilenceMs());
  putNumber("rule2MinUtteranceLengthMs", options.rule2MinUtteranceLengthMs());
  putBool("rule3MustContainNonSilence", options.rule3MustContainNonSilence());
  putNumber("rule3MinTrailingSilenceMs", options.rule3MinTrailingSilenceMs());
  putNumber("rule3MinUtteranceLengthMs", options.rule3MinUtteranceLengthMs());
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  id pathsRaw = options.modelPaths();
  if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
      !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, &pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            "modelPaths: " + pathError, "");
    return;
  }

  SherpaOnnxRunModelLifecycle(@"streamingStt", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::OnlineSttEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveOnlineSttInit(optionMap, pathMap, &config);
  sherpaonnx::OnlineSttInitResult load;
  if (!error.failed()) {
    @try {
      const sherpaonnx::SoRegistryStatus status = g_online_stt_engines.reinit(
          iid,
          [&](sherpaonnx::OnlineSttWrapper &engine) {
            load = engine.initialize(config);
            return load.success;
          },
          [&] { StopOnlineSttPipelineForInstance(iid); });
      error = sherpaonnx::SoRegistryError(status, "STT", iid, sherpaonnx::OnlineSttLoadError(load));
    } @catch (NSException *exception) {
      error = sherpaonnx::SoInitError::Of(sherpaonnx::SoInitErrorKind::kLoad, "",
                                          std::string("Online STT init failed: ") +
                                              [(exception.reason ?: @"") UTF8String]);
    }
  }
  if (error.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  resolve(@{
      @"success": @YES,
      @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(load.providerReport),
  });
  });
}

- (void)startSttPipeline:(NSString *)instanceId
       audioInLiveBufferId:(NSString *)audioInLiveBufferId
      textOutLiveBufferId:(NSString *)textOutLiveBufferId
                 chunkSize:(NSNumber *)chunkSize
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunPipelineStart(@"streamingStt", @"PIPELINE_FAILED", reject, ^{
    // The instance first (blank id, no usable engine), leased for the whole run of the pipeline.
    const std::string instanceKey = OnlineSttInstanceIdOf(instanceId);
    sherpaonnx::SoRegistryStatus leaseStatus = sherpaonnx::SoRegistryStatus::kOk;
    OnlineSttLease engine = g_online_stt_engines.acquire(instanceKey, &leaseStatus);
    if (!engine) {
        RejectOnlineStt(reject, sherpaonnx::SoRegistryError(leaseStatus, "STT", instanceKey));
        return;
    }
    if (audioInLiveBufferId == nil || [audioInLiveBufferId length] == 0) {
        reject(@"STT_BUFFER_NOT_FOUND", @"Input live audio buffer id is required", nil);
        return;
    }
    if (textOutLiveBufferId == nil || [textOutLiveBufferId length] == 0) {
        reject(@"STT_BUFFER_NOT_FOUND", @"Output live text buffer id is required", nil);
        return;
    }

    std::string inputBufferKey = [audioInLiveBufferId UTF8String];
    std::string outputBufferKey = [textOutLiveBufferId UTF8String];

    // A rate of 0 must not turn into "any rate" in the check below.
    const int modelSampleRate = engine->getSampleRate();
    if (modelSampleRate <= 0) {
        RejectOnlineStt(reject, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "STT", instanceKey));
        return;
    }

    // The raw request goes to the shared rule (unset or <= 0 gives the default, a fractional or
    // too large value is rejected), before any buffer is acquired.
    int32_t resolvedChunkSize = 0;
    if (!sherpaonnx::ResolveOnlineSttChunkSize(chunkSize != nil ? [chunkSize doubleValue] : 0,
                                               modelSampleRate, &resolvedChunkSize)) {
        reject([NSString stringWithUTF8String:sherpaonnx::kSttCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption)],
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
    if (SoRejectIfFailed(buf_acquire_start(so_start_codes::kStt, specs, ids, 2, &lease), reject)) {
        return;
    }

    // Busy, after the buffers: a running pipeline rejects, a finished one is dropped.
    std::string existingPipelineId;
    {
        std::lock_guard<std::mutex> lock(g_online_stt_mutex);
        auto pit = g_online_stt_instance_to_pipeline.find(instanceKey);
        if (pit != g_online_stt_instance_to_pipeline.end()) {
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
            reject(@"STT_PIPELINE_ALREADY_RUNNING",
                   [NSString stringWithFormat:@"STT pipeline already running for instance %@", instanceId],
                   nil);
            return;
        }
        if (staleWorker) {
            so_record_stopped_streaming_pipeline(existingPipelineId, staleWorker);
            staleWorker->release();
        }
        std::lock_guard<std::mutex> lock(g_online_stt_mutex);
        g_online_stt_instance_to_pipeline.erase(instanceKey);
    }

    std::string streamId = std::string("stt_pipeline_stream_") +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    if (!engine->createStream(streamId, "")) {
        reject(@"PIPELINE_FAILED", @"Failed to create STT pipeline stream", nil);
        return;
    }

    // Set once the worker's thread runs: from then on the worker owns the stream and the cursor.
    std::shared_ptr<StreamingPipelineWorker> startedWorker;
    auto stopStartedWorker = [&]() {
        // A worker that runs but cannot be watched: stop it and let its own cleanup free the
        // stream and the cursor (releasing the stream here would free it under a running thread).
        if (!startedWorker) return;
        try {
            startedWorker->stop();
            so_record_stopped_streaming_pipeline(startedWorker->pipelineId, startedWorker);
        } catch (...) {
        }
        so_drop_streaming_pipeline(startedWorker->pipelineId, startedWorker);
    };

    // A stream whose worker never ran: freed through a fresh lease (the one of the start went into
    // the worker; the engine may be gone by now, and then its streams went with it).
    auto releaseUnstartedStream = [&]() {
        OnlineSttLease again = g_online_stt_engines.acquire(instanceKey);
        if (again) again->releaseStream(streamId);
    };

    try {
        auto worker = std::make_shared<SttPipelineWorker>(
            std::move(engine),
            streamId,
            lease.liveAudio(0),
            lease.cursor(0),
            lease.liveText(1),
            safeChunkSize
        );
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
        so_start_streaming_pipeline_completion_watcher(self, worker->pipelineId, worker);

        {
            std::lock_guard<std::mutex> lock(g_online_stt_mutex);
            g_online_stt_instance_to_pipeline[instanceKey] = worker->pipelineId;
        }

        resolve(@{ @"pipelineId": [NSString stringWithUTF8String:worker->pipelineId.c_str()] });
    } catch (const std::exception &e) {
        if (startedWorker) stopStartedWorker(); else releaseUnstartedStream();
        reject(@"PIPELINE_FAILED", [NSString stringWithUTF8String:e.what()], nil);
    } catch (...) {
        if (startedWorker) stopStartedWorker(); else releaseUnstartedStream();
        reject(@"PIPELINE_FAILED", @"Failed to start STT pipeline", nil);
    }
  });
}

- (void)destroyStreamingStt:(NSString *)instanceId
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"streamingStt", ^{
    const std::string key = OnlineSttInstanceIdOf(instanceId);
    @try {
        // Deferred-free: the id is gone at once (no new use), its live pipeline is stopped, and the
        // engine is released when its last running use ends. Never waits, never busy; an
        // uninitialized id is dropped too, an unknown one is a no-op.
        const sherpaonnx::SoRegistryStatus status =
            g_online_stt_engines.remove(key, [&] { StopOnlineSttPipelineForInstance(key); });
        if (status == sherpaonnx::SoRegistryStatus::kOk || status == sherpaonnx::SoRegistryStatus::kNotFound) {
            resolve(nil);
            return;
        }
        RejectOnlineStt(reject, sherpaonnx::SoRegistryError(status, "STT", key));
    } @catch (NSException *exception) {
        reject(@"STT_DESTROY_FAILED", [NSString stringWithFormat:@"destroyStreamingStt failed: %@", exception.reason], nil);
    } @catch (...) {
        reject(@"STT_DESTROY_FAILED", [NSString stringWithFormat:@"destroyStreamingStt failed: %@", @"unexpected native error"], nil);
    }
    });
}

@end
