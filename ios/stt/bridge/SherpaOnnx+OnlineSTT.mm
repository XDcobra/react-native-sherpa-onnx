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
#include "sherpa-onnx-model-path-fill.h"

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#import "../../provider/SherpaProviderErrors.h"

static std::unordered_map<std::string, std::unique_ptr<sherpaonnx::OnlineSttWrapper>> g_online_stt_instances;
static std::unordered_map<std::string, std::string> g_online_stt_instance_to_pipeline;
static std::mutex g_online_stt_mutex;

static void FillOnlineSttModelPathsFromDict(
    NSDictionary *dict,
    sherpaonnx::OnlineSttModelPaths &out
) {
    if (dict == nil) return;
    std::map<std::string, std::string> paths;
    for (NSString *key in dict) {
        id value = dict[key];
        if (![value isKindOfClass:[NSString class]]) continue;
        NSString *str = (NSString *)value;
        if ([str length] == 0) continue;
        paths[[key UTF8String]] = [str UTF8String];
    }
    sherpaonnx::FillOnlineSttModelPathsFromStringMap(paths, out);
}

static sherpaonnx::OnlineSttWrapper* getOnlineSttInstance(NSString* instanceId) {
    if (instanceId == nil || [instanceId length] == 0) return nullptr;
    std::string key = [instanceId UTF8String];
    std::lock_guard<std::mutex> lock(g_online_stt_mutex);
    auto it = g_online_stt_instances.find(key);
    return (it != g_online_stt_instances.end() && it->second != nullptr) ? it->second.get() : nullptr;
}

@implementation SherpaOnnx (OnlineSTT)

- (void)initializeStreamingStt:(NSString *)instanceId
                               options:(JS::NativeSherpaOnnx::StreamingSttInitBridgeOptions &)options
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
    // The codegen options struct only lives for the duration of this call, so
    // copy every field into an owned local before the block runs on another queue.
    NSString *initMode = options.initMode();
    NSString *modelDir = options.modelDir();
    NSString *modelType = options.modelType();
    auto enableEndpoint = options.enableEndpoint();
    NSString *decodingMethod = options.decodingMethod();
    auto maxActivePaths = options.maxActivePaths();
    NSString *hotwordsFile = options.hotwordsFile();
    auto hotwordsScore = options.hotwordsScore();
    auto numThreads = options.numThreads();
    NSString *provider = options.provider();
    NSString *ruleFsts = options.ruleFsts();
    NSString *ruleFars = options.ruleFars();
    auto dither = options.dither();
    auto blankPenalty = options.blankPenalty();
    auto debug = options.debug();
    auto rule1MustContainNonSilence = options.rule1MustContainNonSilence();
    auto rule1MinTrailingSilenceMs = options.rule1MinTrailingSilenceMs();
    auto rule1MinUtteranceLengthMs = options.rule1MinUtteranceLengthMs();
    auto rule2MustContainNonSilence = options.rule2MustContainNonSilence();
    auto rule2MinTrailingSilenceMs = options.rule2MinTrailingSilenceMs();
    auto rule2MinUtteranceLengthMs = options.rule2MinUtteranceLengthMs();
    auto rule3MustContainNonSilence = options.rule3MustContainNonSilence();
    auto rule3MinTrailingSilenceMs = options.rule3MinTrailingSilenceMs();
    auto rule3MinUtteranceLengthMs = options.rule3MinUtteranceLengthMs();
    NSString *modelingUnit = options.modelingUnit();
    NSString *bpeVocab = options.bpeVocab();
    id pathsRaw = options.modelPaths();

    SherpaOnnxRunModelLifecycle(@"streamingStt", ^{
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"STT_INVALID_ARGUMENT", @"instanceId is required", nil);
        return;
    }

    const bool isCustomInit = initMode.length > 0 && [initMode isEqualToString:@"custom"];
    if (!isCustomInit && (modelDir == nil || [modelDir length] == 0)) {
        reject(@"STT_INIT_FAILED", @"modelDir is required for initMode auto", nil);
        return;
    }
    if (isCustomInit && (modelType == nil || [modelType length] == 0)) {
        reject(@"STT_INIT_FAILED", @"modelType is required for initMode custom", nil);
        return;
    }

    std::string instanceIdStr = [instanceId UTF8String];
    std::string modelDirStr = modelDir != nil ? [modelDir UTF8String] : "";

    // Only what the caller set goes down; the shared C++ applies every default (sherpa-onnx-online-stt-init-defaults.h).
    sherpaonnx::OnlineSttInitRequest request;
    if (modelType != nil && [modelType length] > 0) request.modelType = std::string([modelType UTF8String]);
    request.enableEndpoint = enableEndpoint;
    if (decodingMethod != nil) request.decodingMethod = std::string([decodingMethod UTF8String]);
    request.maxActivePaths = maxActivePaths;
    request.hotwordsScore = hotwordsScore;
    request.numThreads = numThreads;
    if (provider != nil) request.provider = std::string([provider UTF8String]);
    request.dither = dither;
    request.blankPenalty = blankPenalty;
    request.debug = debug;
    request.rule1MustContainNonSilence = rule1MustContainNonSilence;
    request.rule1MinTrailingSilenceMs = rule1MinTrailingSilenceMs;
    request.rule1MinUtteranceLengthMs = rule1MinUtteranceLengthMs;
    request.rule2MustContainNonSilence = rule2MustContainNonSilence;
    request.rule2MinTrailingSilenceMs = rule2MinTrailingSilenceMs;
    request.rule2MinUtteranceLengthMs = rule2MinUtteranceLengthMs;
    request.rule3MustContainNonSilence = rule3MustContainNonSilence;
    request.rule3MinTrailingSilenceMs = rule3MinTrailingSilenceMs;
    request.rule3MinUtteranceLengthMs = rule3MinUtteranceLengthMs;
    request.hotwordsFile = hotwordsFile != nil ? [hotwordsFile UTF8String] : "";
    request.ruleFsts = ruleFsts != nil ? [ruleFsts UTF8String] : "";
    request.ruleFars = ruleFars != nil ? [ruleFars UTF8String] : "";
    request.modelingUnit = modelingUnit != nil ? [modelingUnit UTF8String] : "";
    request.bpeVocab = bpeVocab != nil ? [bpeVocab UTF8String] : "";

    @try {
        // The model load below takes seconds; g_online_stt_mutex is held only for the
        // lookups before and the insert after it, so other instances stay reachable.
        {
            std::lock_guard<std::mutex> lock(g_online_stt_mutex);
            if (g_online_stt_instances.find(instanceIdStr) != g_online_stt_instances.end()) {
                reject(@"STT_INIT_FAILED", @"Online STT instance already exists", nil);
                return;
            }
        }

        auto wrapper = std::make_unique<sherpaonnx::OnlineSttWrapper>();
        sherpaonnx::OnlineSttInitResult result;
        if (isCustomInit) {
            NSDictionary *pathsDict =
                [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
            if (pathsDict == nil || pathsDict.count == 0) {
                reject(@"STT_INIT_FAILED", @"modelPaths is required for initMode custom", nil);
                return;
            }
            sherpaonnx::OnlineSttModelPaths paths;
            FillOnlineSttModelPathsFromDict(pathsDict, paths);
            result = wrapper->initializeCustom(paths, request);
        } else {
            result = wrapper->initialize(modelDirStr, request);
        }

        const std::string providerReport = result.providerReport;
        if (!result.success) {
            NSString *message = [NSString stringWithUTF8String:result.error.c_str()];
            if (result.errorCode == "STT_OUT_OF_MEMORY") {
                SherpaRejectOutOfMemory(reject, @"STT_OUT_OF_MEMORY", message, providerReport);
            } else if (result.errorCode == "STT_INVALID_ARGUMENT") {
                // Invalid paths found natively before any attempt (a QNN context binary that is not a file).
                reject(@"STT_INVALID_ARGUMENT", message, nil);
            } else {
                SherpaRejectInit(reject, @"STT_INIT_FAILED", message, providerReport);
            }
            return;
        }

        {
            std::lock_guard<std::mutex> lock(g_online_stt_mutex);
            if (g_online_stt_instances.find(instanceIdStr) != g_online_stt_instances.end()) {
                wrapper->unload();
                reject(@"STT_INIT_FAILED", @"Online STT instance already exists", nil);
                return;
            }
            g_online_stt_instances[instanceIdStr] = std::move(wrapper);
        }
        resolve(@{
            @"success": @YES,
            @"executionProvider": SherpaExecutionProviderString(result.executionProvider),
            @"providerAttempts": SherpaProviderAttempts(providerReport),
        });
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Online STT init failed: %@", exception.reason];
        reject(@"STT_INIT_FAILED", errorMsg, nil);
    } @catch (...) {
        NSString *errorMsg = [NSString stringWithFormat:@"Online STT init failed: %@", @"unexpected native error"];
        reject(@"STT_INIT_FAILED", errorMsg, nil);
    }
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
    if (instanceId == nil || [instanceId length] == 0) {
        reject(@"STT_PIPELINE_INSTANCE_NOT_FOUND", @"Online STT instance not found", nil);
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

    std::string instanceKey = [instanceId UTF8String];
    std::string inputBufferKey = [audioInLiveBufferId UTF8String];
    std::string outputBufferKey = [textOutLiveBufferId UTF8String];

    sherpaonnx::OnlineSttWrapper *wrapper = getOnlineSttInstance(instanceId);
    if (!wrapper) {
        reject(@"STT_PIPELINE_INSTANCE_NOT_FOUND", @"Online STT instance not found", nil);
        return;
    }

    // A rate of 0 must not turn into "any rate" in the check below.
    const int modelSampleRate = wrapper->getSampleRate();
    if (modelSampleRate <= 0) {
        reject(@"STT_PIPELINE_INSTANCE_NOT_FOUND", @"Online STT instance not found", nil);
        return;
    }

    // The raw request goes to the shared rule (unset or <= 0 gives the default, a fractional or
    // too large value is rejected), before any buffer is acquired.
    int32_t resolvedChunkSize = 0;
    if (!sherpaonnx::ResolveOnlineSttChunkSize(chunkSize != nil ? [chunkSize doubleValue] : 0,
                                               modelSampleRate, &resolvedChunkSize)) {
        reject(@"STT_INVALID_ARGUMENT",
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

    if (!wrapper->createStream(streamId, "")) {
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

    try {
        auto worker = std::make_shared<SttPipelineWorker>(
            wrapper,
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
        if (startedWorker) stopStartedWorker(); else wrapper->releaseStream(streamId);
        reject(@"PIPELINE_FAILED", [NSString stringWithUTF8String:e.what()], nil);
    } catch (...) {
        if (startedWorker) stopStartedWorker(); else wrapper->releaseStream(streamId);
        reject(@"PIPELINE_FAILED", @"Failed to start STT pipeline", nil);
    }
  });
}

- (void)destroyStreamingStt:(NSString *)instanceId
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"streamingStt", ^{
    if (instanceId == nil || [instanceId length] == 0) {
        resolve(nil);
        return;
    }

    std::string key = [instanceId UTF8String];
    @try {
        std::string pipelineId;
        {
            std::lock_guard<std::mutex> lock(g_online_stt_mutex);
            auto pit = g_online_stt_instance_to_pipeline.find(key);
            if (pit != g_online_stt_instance_to_pipeline.end()) {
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

        std::lock_guard<std::mutex> lock(g_online_stt_mutex);
        auto it = g_online_stt_instances.find(key);
        if (it != g_online_stt_instances.end()) {
            it->second->unload();
            g_online_stt_instances.erase(it);
        }
        g_online_stt_instance_to_pipeline.erase(key);

        resolve(nil);
    } @catch (NSException *exception) {
        reject(@"STT_INTERNAL_ERROR", [NSString stringWithFormat:@"destroyStreamingStt failed: %@", exception.reason], nil);
    } @catch (...) {
        reject(@"STT_INTERNAL_ERROR", [NSString stringWithFormat:@"destroyStreamingStt failed: %@", @"unexpected native error"], nil);
    }
    });
}

@end
