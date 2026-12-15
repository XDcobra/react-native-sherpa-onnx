/**
 * SherpaOnnx+OnlineSTT.mm
 *
 * Pipeline-only online STT bridge:
 * - initializeStreamingStt
 * - startSttPipeline (live audio -> live text)
 * - destroyStreamingStt
 */

#include "SoValueObjC.h"
#include "common/ProviderJsValue.h"
#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#include "SoLifecycleGuard.h"
#import <React/RCTLog.h>

#include "PaLiveEntry.h"
#include "AudioRegistry.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "TextRegistry.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "SoShutdown.h"
#include "../pipeline/SttPipelineWorker.h"
#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "sherpa-onnx-online-stt-init.h"
#include "init/SoEngineRegistry.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "SoOptionMap.h"

#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"
#include "init/SoGuardedReinit.h"

namespace {
// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): a live pipeline holds one
// for its run; a re-init or destroy of the id stops the pipeline and waits for the lease.
sherpaonnx::SoEngineRegistry<sherpaonnx::OnlineSttWrapper> g_online_stt_engines;
using OnlineSttLease = sherpaonnx::SoEngineLease<sherpaonnx::OnlineSttWrapper>;

/** The live pipeline of each online STT instance and the start reservations (common/SoStartReservations.h). */
SoInstancePipelines &OnlineSttPipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}

// The quiesce step of a re-init or a destroy, before the engine is released: revokes the starts that
// are on their way, stops (joins), records and drops the live pipeline of the instance.
void StopOnlineSttPipelineForInstance(const std::string &key) {
  OnlineSttPipelines().stopActive(key);
}
}  // namespace

extern "C" void sherpaonnx_online_stt_invalidate_all(void) {
  SoShutdownEngines("OnlineSTT", g_online_stt_engines);
}

@implementation SherpaOnnx (OnlineSTT)

- (void)initializeStreamingStt:(NSString *)instanceId
                               options:(JS::NativeSherpaOnnx::StreamingSttInitBridgeOptions &)options
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const SoLifecycleGuard guard{reject, sherpaonnx::kSttCodes, SoLifecycleGuard::Init};
  try {
  const std::string iid = InstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of stt/sherpa-onnx-online-stt-init.h,
  // guarded by jest against the codegen spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  SoPut(optionMap, "initMode", options.initMode());
  SoPut(optionMap, "modelDir", options.modelDir());
  SoPut(optionMap, "modelType", options.modelType());
  SoPut(optionMap, "quantization", options.quantization());
  SoPut(optionMap, "enableEndpoint", options.enableEndpoint());
  SoPut(optionMap, "decodingMethod", options.decodingMethod());
  SoPut(optionMap, "maxActivePaths", options.maxActivePaths());
  SoPut(optionMap, "hotwordsFile", options.hotwordsFile());
  SoPut(optionMap, "hotwordsScore", options.hotwordsScore());
  SoPut(optionMap, "modelingUnit", options.modelingUnit());
  SoPut(optionMap, "bpeVocab", options.bpeVocab());
  SoPut(optionMap, "numThreads", options.numThreads());
  SoPut(optionMap, "provider", options.provider());
  SoPut(optionMap, "ruleFsts", options.ruleFsts());
  SoPut(optionMap, "ruleFars", options.ruleFars());
  SoPut(optionMap, "dither", options.dither());
  SoPut(optionMap, "blankPenalty", options.blankPenalty());
  SoPut(optionMap, "debug", options.debug());
  SoPut(optionMap, "rule1MustContainNonSilence", options.rule1MustContainNonSilence());
  SoPut(optionMap, "rule1MinTrailingSilenceMs", options.rule1MinTrailingSilenceMs());
  SoPut(optionMap, "rule1MinUtteranceLengthMs", options.rule1MinUtteranceLengthMs());
  SoPut(optionMap, "rule2MustContainNonSilence", options.rule2MustContainNonSilence());
  SoPut(optionMap, "rule2MinTrailingSilenceMs", options.rule2MinTrailingSilenceMs());
  SoPut(optionMap, "rule2MinUtteranceLengthMs", options.rule2MinUtteranceLengthMs());
  SoPut(optionMap, "rule3MustContainNonSilence", options.rule3MustContainNonSilence());
  SoPut(optionMap, "rule3MinTrailingSilenceMs", options.rule3MinTrailingSilenceMs());
  SoPut(optionMap, "rule3MinUtteranceLengthMs", options.rule3MinUtteranceLengthMs());
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  if (!SoModelPathsFromObject(options.modelPaths(), &pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            pathError, "");
    return;
  }

  guard.enqueue(@"streamingStt", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::OnlineSttEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveOnlineSttInit(optionMap, pathMap, &config);
  sherpaonnx::OnlineSttInitResult load;
  NSDictionary *payload = nil;
  if (!error.failed()) {
    @try {
      error = sherpaonnx::SoReinitGuarded(
        g_online_stt_engines, "STT", iid,
        [&](sherpaonnx::OnlineSttWrapper &engine) {
            load = engine.initialize(config);
            if (load.success) payload = SoValueToNSDictionary(sherpaonnx::BuildInitSuccessValue(load));
            return load.success;
          },
        [&] { StopOnlineSttPipelineForInstance(iid); }, [&] { return sherpaonnx::OnlineSttLoadError(load); });
    } @catch (NSException *exception) {
      error = sherpaonnx::SoInitError::Of(sherpaonnx::SoInitErrorKind::kLoad, "",
                                          std::string("Online STT init failed: ") +
                                              [(exception.reason ?: @"") UTF8String]);
    } @catch (...) {
      error = sherpaonnx::SoInitError::Of(sherpaonnx::SoInitErrorKind::kLoad, "", "Native initialization failed");
    }
  }
  if (error.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSttCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  resolve(payload);
  });
  } catch (...) {
    guard.rejectException();
  }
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
    const std::string instanceKey = InstanceIdOf(instanceId);
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    auto reservation = OnlineSttPipelines().reserve(instanceKey);
    sherpaonnx::SoRegistryStatus leaseStatus = sherpaonnx::SoRegistryStatus::kOk;
    OnlineSttLease engine = g_online_stt_engines.acquire(instanceKey, &leaseStatus);
    if (!engine) {
        SoRejectInitError(reject, sherpaonnx::kSttCodes, sherpaonnx::SoRegistryError(leaseStatus, "STT", instanceKey));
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
        SoRejectInitError(reject, sherpaonnx::kSttCodes, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "STT", instanceKey));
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
    if (OnlineSttPipelines().isRunning(instanceKey) ||
        !OnlineSttPipelines().replaceActive(instanceKey)) {
        reject(@"STT_PIPELINE_ALREADY_RUNNING",
               [NSString stringWithFormat:@"STT pipeline already running for instance %@", instanceId],
               nil);
        return;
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

        if (!reservation.commit(worker->pipelineId)) {
            // A destroy or re-init of the id ran since the start began and may have missed the worker.
            so_stop_pipeline_for_replace(worker->pipelineId, worker);
            startedWorker = nullptr;
            SoRejectInitError(reject, sherpaonnx::kSttCodes, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "STT", instanceKey));
            return;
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
  const SoLifecycleGuard guard{reject, sherpaonnx::kSttCodes, SoLifecycleGuard::Destroy};
  try {
    guard.enqueue(@"streamingStt", ^{
    @try {
        const std::string key = InstanceIdOf(instanceId);
        // Deferred-free: the id is gone at once (no new use), its live pipeline is stopped, and the
        // engine is released when its last running use ends. Never waits, never busy; an
        // uninitialized id is dropped too, an unknown one is a no-op.
        sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
        if (!SoRemoveOrReject(reject, sherpaonnx::kSttCodes, g_online_stt_engines, key,
                              [&] { StopOnlineSttPipelineForInstance(key); }, &status)) return;
        if (status == sherpaonnx::SoRegistryStatus::kOk || status == sherpaonnx::SoRegistryStatus::kNotFound) {
            resolve(nil);
            return;
        }
        SoRejectInitError(reject, sherpaonnx::kSttCodes, sherpaonnx::SoRegistryError(status, "STT", key));
    } @catch (NSException *exception) {
        reject(@"STT_DESTROY_FAILED", [NSString stringWithFormat:@"destroyStreamingStt failed: %@", exception.reason], nil);
    } @catch (...) {
        reject(@"STT_DESTROY_FAILED", [NSString stringWithFormat:@"destroyStreamingStt failed: %@", @"unexpected native error"], nil);
    }
    });
  } catch (...) {
    guard.rejectException();
  }
}

@end
