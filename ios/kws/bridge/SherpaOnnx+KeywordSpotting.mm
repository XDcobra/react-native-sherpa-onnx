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
#include "sherpa-onnx-kws-init.h"
#include "sherpa-onnx-kws-engine-wrapper.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"
#include "../core/KwsBridgeState.h"
#include "../pipeline/KwsStreamingPipelineWorker.h"

#include <algorithm>
#include <chrono>
#include <memory>
#include <sstream>
#include <string>
#include <optional>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "init/SoGuardedReinit.h"
#include "SoObjC.h"

namespace {

using KwsLease = sherpaonnx::SoEngineLease<sherpaonnx::KwsEngineWrapper>;

/** The lease of `iid`, or none after rejecting KWS_INVALID_ARGUMENT / KWS_INSTANCE_NOT_FOUND. */
KwsLease AcquireKwsOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  KwsLease lease = KwsEngines().acquire(iid, &status);
  if (!lease) SoRejectInitError(reject, sherpaonnx::kKwsCodes, sherpaonnx::SoRegistryError(status, "keyword spotting", iid));
  return lease;
}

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

}  // namespace

@implementation SherpaOnnx (KeywordSpotting)

- (void)initializeKws:(NSString *)instanceId
                          options:(JS::NativeSherpaOnnx::KwsInitBridgeOptions &)options
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const SoLifecycleGuard guard{reject, sherpaonnx::kKwsCodes, SoLifecycleGuard::Init};
  try {
  const std::string iid = InstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kKwsCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // an owned typed map here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the rows of kws/sherpa-onnx-kws-init.h, guarded by jest against the
  // codegen spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  SoPut(optionMap, "encoder", options.encoder());
  SoPut(optionMap, "decoder", options.decoder());
  SoPut(optionMap, "joiner", options.joiner());
  SoPut(optionMap, "tokens", options.tokens());
  SoPut(optionMap, "keywords", options.keywords());
  SoPut(optionMap, "keywordsScore", options.keywordsScore());
  SoPut(optionMap, "keywordsThreshold", options.keywordsThreshold());
  SoPut(optionMap, "numTrailingBlanks", options.numTrailingBlanks());
  SoPut(optionMap, "maxActivePaths", options.maxActivePaths());
  SoPut(optionMap, "numThreads", options.numThreads());
  SoPut(optionMap, "provider", options.provider());
  SoPut(optionMap, "debug", options.debug());

  guard.enqueue(@"kws", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the streaming pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::KwsEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveKwsInit(optionMap, {}, &config);
  sherpaonnx::KwsEngineInitResult load;
  NSDictionary *payload = nil;
  if (!error.failed()) {
    error = sherpaonnx::SoReinitGuarded(
        KwsEngines(), "keyword spotting", iid,
        [&](sherpaonnx::KwsEngineWrapper &engine) {
          load = engine.initialize(config);
          if (load.success) payload = SoValueToNSDictionary(sherpaonnx::BuildInitSuccessValue(load));
          return load.success;
        },
        [&] { KwsPipelines().stopActive(iid); }, [&] { return sherpaonnx::KwsLoadError(load.outOfMemory, load.providerFailed, load.error); });
  }
  if (error.failed()) {
    RCTLogWarn(@"[SherpaOnnx:kws] initializeKws failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kKwsCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  RCTLogInfo(@"[SherpaOnnx:kws] initialized instanceId=%@", instanceId);
  resolve(payload);
  });
  } catch (...) {
    guard.rejectException();
  }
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
  const std::string instanceKey = InstanceIdOf(instanceId);
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so it
  // can never miss the pipeline (common/SoStartReservations.h).
  auto reservation = KwsPipelines().reserve(instanceKey);
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run of
  // the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce step) and
  // the engine is released when it ended.
  KwsLease wrapper = AcquireKwsOrReject(instanceKey, reject);
  if (!wrapper) return;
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

  const std::string inputBufferKey = [audioInLiveBufferId UTF8String];
  const std::string outputBufferKey = [textOutLiveBufferId UTF8String];

  // A rate of 0 must not turn into "any rate" in the check below.
  const int modelSampleRate = wrapper->getSampleRate();
  if (modelSampleRate <= 0) {
    SoRejectInitError(reject, sherpaonnx::kKwsCodes, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "keyword spotting",
                                                  instanceKey));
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

  // Busy, after the buffers: a running pipeline rejects (one stream per instance), a finished one
  // is dropped from the registry.
  if (KwsPipelines().isRunning(instanceKey) ||
      !KwsPipelines().replaceActive(instanceKey)) {
    reject(@"KWS_PIPELINE_ALREADY_RUNNING",
           [NSString stringWithFormat:
               @"Keyword spotting pipeline already running for instance %@",
               instanceId],
           nil);
    return;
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

  try {
    // The worker owns the engine lease, the stream and the cursor from here on (it releases them
    // even if it never runs).
    auto worker = std::make_shared<KwsStreamingPipelineWorker>(
        std::move(wrapper), streamId, lease.liveAudio(0), lease.cursor(0), lease.liveText(1),
        safeChunkSize);
    lease.claimCursor(0);

    // Registered, started and watched in one step: a watcher that cannot start stops the worker again.
    so_register_and_start_streaming_pipeline(self, worker->pipelineId, worker);
    if (!reservation.commit(worker->pipelineId)) {
      // A destroy or re-init of the id ran since the start began and may have missed the worker.
      so_stop_pipeline_for_replace(worker->pipelineId, worker);
      SoRejectInitError(reject, sherpaonnx::kKwsCodes, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "keyword spotting",
                                                    instanceKey));
      return;
    }

    RCTLogInfo(@"[SherpaOnnx:kws] pipeline start instanceId=%@ pipelineId=%@",
               instanceId,
               [NSString stringWithUTF8String:worker->pipelineId.c_str()]);
    resolve(@{
      @"pipelineId" :
          [NSString stringWithUTF8String:worker->pipelineId.c_str()]
    });
  } catch (const std::exception &e) {
    reject(@"PIPELINE_FAILED",
           [NSString stringWithUTF8String:e.what()], nil);
  } catch (...) {
    reject(@"PIPELINE_FAILED",
           @"Failed to start keyword spotting pipeline", nil);
  }
  });
}

- (void)destroyKws:(NSString *)instanceId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  const SoLifecycleGuard guard{reject, sherpaonnx::kKwsCodes, SoLifecycleGuard::Destroy};
  try {
  guard.enqueue(@"kws", ^{
  // Deferred-free: the id is gone at once (a new use is KWS_INSTANCE_NOT_FOUND), the streaming
  // pipeline stops, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is KWS_INVALID_ARGUMENT.
  const std::string iid = InstanceIdOf(instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  if (!SoRemoveOrReject(reject, sherpaonnx::kKwsCodes, KwsEngines(), iid,
                        [&] { KwsPipelines().stopActive(iid); }, &status)) {
    return;
  }
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    SoRejectInitError(reject, sherpaonnx::kKwsCodes, sherpaonnx::SoRegistryError(status, "keyword spotting", iid));
    return;
  }
  RCTLogInfo(@"[SherpaOnnx:kws] unloaded instanceId=%@", instanceId);
  resolve(nil);
  });
  } catch (...) {
    guard.rejectException();
  }
}

@end
