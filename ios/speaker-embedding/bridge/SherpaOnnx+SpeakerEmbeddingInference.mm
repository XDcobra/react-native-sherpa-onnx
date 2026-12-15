#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#include "SoLifecycleGuard.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "OfflineRunCodes.h"
#include "SegmentRegistry.h"
#include "SoCancel.h"
#include "SoReject.h"
#include "../core/SpeakerEmbeddingBridgeState.h"
#include "../core/SpeakerEmbeddingBridgeUtils.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-speaker-embedding-init.h"
#include "sherpa-onnx-speaker-embedding-wrapper.h"
#include "speaker-embedding-registry.h"
#include "SoOptionMap.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"
#include "SoValueObjC.h"
#include "SpeakerEmbeddingJsValue.h"
#include "init/SoGuardedReinit.h"

namespace {

using ExtractorLease = sherpaonnx::SpeakerEmbeddingExtractorLease;
using ManagerLease = sherpaonnx::SpeakerEmbeddingManagerLease;

/** Rejects a failed manager create like every other init: the code of the row, `userInfo.attempts` (empty here). */
void RejectSpeakerEmbeddingManagerInit(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  SherpaRejectInitFailure(reject, sherpaonnx::kSpeakerEmbeddingManagerCodes.codeFor(error.kind), error.message, "");
}

/** The lease of the extractor `iid`, or none after rejecting INVALID_ARGUMENT / INSTANCE_NOT_FOUND. */
ExtractorLease AcquireExtractorOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  ExtractorLease lease = sherpaonnx::SpeakerEmbeddingExtractors().acquire(iid, &status);
  if (!lease) {
    SoRejectInitError(reject, sherpaonnx::kSpeakerEmbeddingCodes,
                           sherpaonnx::SoRegistryError(status, "speaker embedding extractor", iid));
  }
  return lease;
}

/** The lease of the manager `mid`, or none after rejecting INVALID_ARGUMENT / INSTANCE_NOT_FOUND. */
ManagerLease AcquireManagerOrReject(const std::string &mid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  ManagerLease lease = sherpaonnx::SpeakerEmbeddingManagers().acquire(mid, &status);
  if (!lease) {
    SoRejectInitError(reject, sherpaonnx::kSpeakerEmbeddingManagerCodes,
                           sherpaonnx::SoRegistryError(status, "speaker embedding manager", mid));
  }
  return lease;
}

/** Rejects the failed compute of `extractor` (its code and message, a provider failure with its provider). */
void RejectComputeFailure(RCTPromiseRejectBlock reject,
                          const sherpaonnx::SpeakerEmbeddingExtractorWrapper &extractor) {
  const auto message = sherpaonnx::SpeakerComputeErrorMessage(extractor.lastError());
  const auto code = sherpaonnx::SpeakerComputeErrorCode(extractor.lastErrorCode());
  SherpaRejectRun(reject, @"SPEAKER_EMBEDDING_COMPUTE_FAILED", code, NSStringFromUtf8(message),
                  extractor.executionProvider());
}

std::vector<float> NSArrayToFloatVector(NSArray *arr) {
  std::vector<float> out;
  if (arr == nil) return out;
  out.reserve([arr count]);
  for (id value in arr) {
    if ([value isKindOfClass:[NSNumber class]]) {
      out.push_back([(NSNumber *)value floatValue]);
    } else {
      out.push_back(0.f);
    }
  }
  return out;
}

}  // namespace

@implementation SherpaOnnx (SpeakerEmbedding)

- (void)initializeSpeakerEmbeddingExtractor:(NSString *)instanceId
                                    options:(JS::NativeSherpaOnnx::SpeakerEmbeddingInitBridgeOptions &)options
                                    resolve:(RCTPromiseResolveBlock)resolve
                                     reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const SoLifecycleGuard guard{reject, sherpaonnx::kSpeakerEmbeddingCodes, SoLifecycleGuard::Init};
  try {
  const std::string iid = InstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSpeakerEmbeddingCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of
  // speaker-embedding/sherpa-onnx-speaker-embedding-init.h, guarded by jest against the codegen
  // spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  SoPut(optionMap, "initMode", options.initMode());
  SoPut(optionMap, "modelDir", options.modelDir());
  SoPut(optionMap, "modelType", options.modelType());
  SoPut(optionMap, "quantization", options.quantization());
  SoPut(optionMap, "numThreads", options.numThreads());
  SoPut(optionMap, "provider", options.provider());
  SoPut(optionMap, "debug", options.debug());
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  if (!SoModelPathsFromObject(options.modelPaths(), &pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSpeakerEmbeddingCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            pathError, "");
    return;
  }

  guard.enqueue(@"speakerEmbedding", ^{
  // Resolved first (a failure leaves the old engine untouched); then the shared registry re-inits
  // the id: busy check, close, stop the live pipeline, drain, release, load.
  sherpaonnx::SpeakerEmbeddingEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveSpeakerEmbeddingInit(optionMap, pathMap, &config);
  sherpaonnx::SpeakerEmbeddingInitializeResult load;
  if (!error.failed()) {
    error = sherpaonnx::SoReinitGuarded(
        sherpaonnx::SpeakerEmbeddingExtractors(), "speaker embedding extractor", iid,
        [&](sherpaonnx::SpeakerEmbeddingExtractorWrapper &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] {
          sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationPipelines().stopActive(iid);
          sherpaonnx::SpeakerEmbeddingRuns().StopAll(iid);
        }, [&] { return sherpaonnx::SpeakerEmbeddingLoadError(load); });
  }
  if (error.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kSpeakerEmbeddingCodes.codeFor(error.kind), error.message,
                            load.providerReport);
    return;
  }
  resolve(@{
    @"success": @YES,
    @"dim": @(load.dim),
    @"modelType": [NSString stringWithUTF8String:load.modelType.c_str()] ?: @"unknown",
    @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
    @"providerAttempts": SherpaProviderAttempts(load.providerReport)
  });
    });
  } catch (...) {
    guard.rejectException();
  }
}

- (void)computeSpeakerEmbeddingOffline:(NSString *)instanceId
                        audioBufferId:(NSString *)audioBufferId
                          startSample:(NSNumber *)startSample
                            endSample:(NSNumber *)endSample
                          operationId:(NSString *)operationId
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded). Leased here, on the module queue, in
  // call order: a re-init that follows waits for the call (or answers busy), a destroy resolves at
  // once and the engine is released when the call ends.
  // A compute with an operationId registers before it leases (a destroy / re-init quiesce then sees
  // every run that holds or is about to hold a lease and cancels it: SPEAKER_EMBEDDING_CANCELLED,
  // template v2.5); the operation's token is linked inside the run block. Without an operationId the
  // compute has no cancel hook and finishes on its lease.
  std::shared_ptr<sherpaonnx::so_run::RunGuard> runGuard;
  if (operationId != nil && [operationId length] > 0) {
    runGuard = std::make_shared<sherpaonnx::so_run::RunGuard>(sherpaonnx::SpeakerEmbeddingRuns(),
                                                              InstanceIdOf(instanceId));
  }
  ExtractorLease extractorLease = AcquireExtractorOrReject(InstanceIdOf(instanceId), reject);
  if (!extractorLease) return;
  auto extractorRef = std::make_shared<ExtractorLease>(std::move(extractorLease));
  if (audioBufferId == nil || [audioBufferId length] == 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT", @"audioBufferId is required", nil);
    return;
  }

  const bool hasStart = startSample != nil;
  const bool hasEnd = endSample != nil;
  if (hasStart != hasEnd) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
           @"startSample and endSample must both be provided or both omitted",
           nil);
    return;
  }

  const std::string audioInId = [audioBufferId UTF8String];
  // One shared preflight (kind, existence, not empty), the same on both platforms.
  PaOfflineSampleView wholeView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSpeakerEmbedding, audioInId, -1, -1,
                                                  &wholeView),
                       reject)) {
    return;
  }
  const int inSampleRate = wholeView.sampleRate;
  const int inNumSamples = static_cast<int>(wholeView.count);
  wholeView = PaOfflineSampleView{};

  // Runs off the method queue so a cancel can be delivered while it computes.
  // The operation registers inside the block; a cancel that arrives first is
  // kept by the registry and applied here.
  const std::string operationIdStr =
      operationId != nil ? std::string([operationId UTF8String]) : std::string();
  dispatch_async(SherpaOnnxInstanceQueue(@"speakerEmbedding", instanceId), ^{
  sherpaonnx::cancel::ScopedCancel operation(operationIdStr, sherpaonnx::cancel::Early::kHonour);
  if (runGuard) runGuard->Link(operation.token());
  @try {
    int rangeStart = -1;
    int rangeEnd = -1;
    if (hasStart) {
      // The shared clamp (so_clamp_sample_range), the same as Android and the other modules.
      SoSampleRange range;
      range.has = true;
      range.start = [startSample doubleValue];
      range.end = [endSample doubleValue];
      if (!so_clamp_sample_range(range, inNumSamples, &rangeStart, &rangeEnd)) {
        resolve(SoValueToNSDictionary(sherpaonnx::BuildSpeakerEmbeddingJsValue(std::vector<float>{})));
        return;
      }
    }

    PaOfflineSampleView pcmView;
    if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSpeakerEmbedding, audioInId,
                                                  rangeStart, rangeEnd, &pcmView),
                         reject)) {
      return;
    }

    sherpaonnx::SpeakerEmbeddingExtractorWrapper *extractor = extractorRef->get();
    std::vector<float> embedding = extractor->computeFromSamples(
        pcmView.data, static_cast<int32_t>(pcmView.count), pcmView.sampleRate,
        operation.token().get());
    if (embedding.empty()) {
      RejectComputeFailure(reject, *extractor);
      return;
    }

    resolve(SoValueToNSDictionary(sherpaonnx::BuildSpeakerEmbeddingJsValue(std::move(embedding))));
  } @catch (NSException *exception) {
    reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
           [NSString stringWithFormat:@"Speaker embedding compute failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
           [NSString stringWithFormat:@"Speaker embedding compute failed: %@", @"unexpected native error"],
           nil);
  }
  });
}

- (void)cancelSpeakerEmbedding:(NSString *)operationId
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  if (operationId != nil && [operationId length] > 0) {
    sherpaonnx::cancel::Cancel(std::string([operationId UTF8String]));
  }
  resolve(nil);
}

- (void)identifySpeakerOffline:(NSString *)instanceId
                     managerId:(NSString *)managerId
                 audioBufferId:(NSString *)audioBufferId
                     threshold:(double)threshold
                   startSample:(NSNumber *)startSample
                     endSample:(NSNumber *)endSample
                   operationId:(NSString *)operationId
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded). Leased here, on the module queue, in
  // call order: a re-init that follows waits for the call (or answers busy), a destroy resolves at
  // once and the engine is released when the call ends.
  // A compute with an operationId registers before it leases (a destroy / re-init quiesce then sees
  // every run that holds or is about to hold a lease and cancels it: SPEAKER_EMBEDDING_CANCELLED,
  // template v2.5); the operation's token is linked inside the run block. Without an operationId the
  // compute has no cancel hook and finishes on its lease.
  std::shared_ptr<sherpaonnx::so_run::RunGuard> runGuard;
  if (operationId != nil && [operationId length] > 0) {
    runGuard = std::make_shared<sherpaonnx::so_run::RunGuard>(sherpaonnx::SpeakerEmbeddingRuns(),
                                                              InstanceIdOf(instanceId));
  }
  ExtractorLease extractorLease = AcquireExtractorOrReject(InstanceIdOf(instanceId), reject);
  if (!extractorLease) return;
  auto extractorRef = std::make_shared<ExtractorLease>(std::move(extractorLease));
  // The manager is only checked here (a blank or unknown id answers before any work); its lease is
  // taken around the one manager call below, never across the compute.
  if (!AcquireManagerOrReject(InstanceIdOf(managerId), reject)) return;
  const std::string managerIdStr = InstanceIdOf(managerId);
  if (audioBufferId == nil || [audioBufferId length] == 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT", @"audioBufferId is required", nil);
    return;
  }

  const bool hasStart = startSample != nil;
  const bool hasEnd = endSample != nil;
  if (hasStart != hasEnd) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
           @"startSample and endSample must both be provided or both omitted",
           nil);
    return;
  }

  const std::string audioInId = [audioBufferId UTF8String];
  // One shared preflight (kind, existence, not empty), the same on both platforms.
  PaOfflineSampleView wholeView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSpeakerEmbedding, audioInId, -1, -1,
                                                  &wholeView),
                       reject)) {
    return;
  }
  const int inSampleRate = wholeView.sampleRate;
  const int inNumSamples = static_cast<int>(wholeView.count);
  wholeView = PaOfflineSampleView{};

  // Off the method queue so a cancel can be delivered while it computes.
  const std::string operationIdStr =
      operationId != nil ? std::string([operationId UTF8String]) : std::string();
  dispatch_async(SherpaOnnxInstanceQueue(@"speakerEmbedding", instanceId), ^{
  sherpaonnx::cancel::ScopedCancel operation(operationIdStr, sherpaonnx::cancel::Early::kHonour);
  if (runGuard) runGuard->Link(operation.token());
  @try {
    int rangeStart = -1;
    int rangeEnd = -1;
    if (hasStart) {
      // The shared clamp (so_clamp_sample_range), the same as Android and the other modules.
      SoSampleRange range;
      range.has = true;
      range.start = [startSample doubleValue];
      range.end = [endSample doubleValue];
      if (!so_clamp_sample_range(range, inNumSamples, &rangeStart, &rangeEnd)) {
        resolve(@{ @"name": @"" });
        return;
      }
    }

    PaOfflineSampleView pcmView;
    if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSpeakerEmbedding, audioInId,
                                                  rangeStart, rangeEnd, &pcmView),
                         reject)) {
      return;
    }

    sherpaonnx::SpeakerEmbeddingExtractorWrapper *extractor = extractorRef->get();
    std::vector<float> embedding =
        extractor->computeFromSamples(
            pcmView.data, static_cast<int32_t>(pcmView.count), pcmView.sampleRate,
            operation.token().get());
    if (embedding.empty()) {
      RejectComputeFailure(reject, *extractor);
      return;
    }
    ManagerLease manager = AcquireManagerOrReject(managerIdStr, reject);
    if (!manager) return;
    std::string matchedName =
        manager->search(embedding, static_cast<float>(threshold));

    resolve(@{
      @"name": [NSString stringWithUTF8String:matchedName.c_str()] ?: @""
    });
  } @catch (NSException *exception) {
    reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
           [NSString stringWithFormat:@"Speaker identify offline failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
           [NSString stringWithFormat:@"Speaker identify offline failed: %@", @"unexpected native error"],
           nil);
  }
  });
}

- (void)verifySpeakerOffline:(NSString *)instanceId
                   managerId:(NSString *)managerId
               audioBufferId:(NSString *)audioBufferId
                        name:(NSString *)name
                   threshold:(double)threshold
                 startSample:(NSNumber *)startSample
                   endSample:(NSNumber *)endSample
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded). Leased here, on the module queue, in
  // call order: a re-init that follows waits for the call (or answers busy), a destroy resolves at
  // once and the engine is released when the call ends.
  ExtractorLease extractorLease = AcquireExtractorOrReject(InstanceIdOf(instanceId), reject);
  if (!extractorLease) return;
  auto extractorRef = std::make_shared<ExtractorLease>(std::move(extractorLease));
  // The manager is only checked here (a blank or unknown id answers before any work); its lease is
  // taken around the one manager call below, never across the compute.
  if (!AcquireManagerOrReject(InstanceIdOf(managerId), reject)) return;
  const std::string managerIdStr = InstanceIdOf(managerId);
  if (name == nil || [name length] == 0) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"name is required", nil);
    return;
  }
  if (audioBufferId == nil || [audioBufferId length] == 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT", @"audioBufferId is required", nil);
    return;
  }

  const bool hasStart = startSample != nil;
  const bool hasEnd = endSample != nil;
  if (hasStart != hasEnd) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
           @"startSample and endSample must both be provided or both omitted",
           nil);
    return;
  }

  const std::string nameStr = [name UTF8String];
  const std::string audioInId = [audioBufferId UTF8String];
  // One shared preflight (kind, existence, not empty), the same on both platforms.
  PaOfflineSampleView wholeView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSpeakerEmbedding, audioInId, -1, -1,
                                                  &wholeView),
                       reject)) {
    return;
  }
  const int inSampleRate = wholeView.sampleRate;
  const int inNumSamples = static_cast<int>(wholeView.count);
  wholeView = PaOfflineSampleView{};

  // Off the module queue, one call per instance at a time.
  SherpaOnnxRunInference(@"speakerEmbedding", instanceId, ^{
  @try {
    int rangeStart = -1;
    int rangeEnd = -1;
    if (hasStart) {
      // The shared clamp (so_clamp_sample_range), the same as Android and the other modules.
      SoSampleRange range;
      range.has = true;
      range.start = [startSample doubleValue];
      range.end = [endSample doubleValue];
      if (!so_clamp_sample_range(range, inNumSamples, &rangeStart, &rangeEnd)) {
        resolve(@{ @"ok": @NO });
        return;
      }
    }

    PaOfflineSampleView pcmView;
    if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSpeakerEmbedding, audioInId,
                                                  rangeStart, rangeEnd, &pcmView),
                         reject)) {
      return;
    }

    sherpaonnx::SpeakerEmbeddingExtractorWrapper *extractor = extractorRef->get();
    std::vector<float> embedding =
        extractor->computeFromSamples(
            pcmView.data, static_cast<int32_t>(pcmView.count), pcmView.sampleRate);
    if (embedding.empty()) {
      RejectComputeFailure(reject, *extractor);
      return;
    }
    ManagerLease manager = AcquireManagerOrReject(managerIdStr, reject);
    if (!manager) return;
    bool verified =
        manager->verify(nameStr, embedding, static_cast<float>(threshold));

    resolve(@{ @"ok": @(verified) });
  } @catch (NSException *exception) {
    reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
           [NSString stringWithFormat:@"Speaker verify offline failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
           [NSString stringWithFormat:@"Speaker verify offline failed: %@", @"unexpected native error"],
           nil);
  }
  });
}

- (void)enrollSpeakerOffline:(NSString *)instanceId
                   managerId:(NSString *)managerId
                        name:(NSString *)name
              audioBufferIds:(NSArray *)audioBufferIds
                startSamples:(NSArray *)startSamples
                  endSamples:(NSArray *)endSamples
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded). Leased here, on the module queue, in
  // call order: a re-init that follows waits for the call (or answers busy), a destroy resolves at
  // once and the engine is released when the call ends.
  ExtractorLease extractorLease = AcquireExtractorOrReject(InstanceIdOf(instanceId), reject);
  if (!extractorLease) return;
  auto extractorRef = std::make_shared<ExtractorLease>(std::move(extractorLease));
  // The manager is only checked here (a blank or unknown id answers before any work); its lease is
  // taken around the one manager call below, never across the compute.
  if (!AcquireManagerOrReject(InstanceIdOf(managerId), reject)) return;
  const std::string managerIdStr = InstanceIdOf(managerId);
  if (name == nil || [name length] == 0) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"name is required", nil);
    return;
  }
  if (audioBufferIds == nil || ![audioBufferIds isKindOfClass:[NSArray class]] ||
      [audioBufferIds count] == 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
           @"audioBufferIds must contain at least one buffer id", nil);
    return;
  }

  const NSUInteger countIds = [audioBufferIds count];
  const bool hasStarts = startSamples != nil && ![startSamples isEqual:[NSNull null]];
  const bool hasEnds = endSamples != nil && ![endSamples isEqual:[NSNull null]];
  if (hasStarts != hasEnds) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
           @"startSamples and endSamples must both be provided or both omitted",
           nil);
    return;
  }
  if (hasStarts) {
    if (![startSamples isKindOfClass:[NSArray class]] ||
        ![endSamples isKindOfClass:[NSArray class]] ||
        [startSamples count] != countIds || [endSamples count] != countIds) {
      reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
             @"startSamples and endSamples must match audioBufferIds length",
             nil);
      return;
    }
  }

  const std::string nameStr = [name UTF8String];

  // Off the module queue, one call per instance at a time.
  SherpaOnnxRunInference(@"speakerEmbedding", instanceId, ^{
  @try {
    sherpaonnx::SpeakerEmbeddingExtractorWrapper *extractor = extractorRef->get();

    std::vector<std::vector<float>> embeddings;
    embeddings.reserve(countIds);

    for (NSUInteger i = 0; i < countIds; i++) {
      id idObj = audioBufferIds[i];
      if (![idObj isKindOfClass:[NSString class]] || [(NSString *)idObj length] == 0) {
        reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
               [NSString stringWithFormat:@"audioBufferIds[%lu] is required", (unsigned long)i],
               nil);
        return;
      }
      NSString *audioBufferId = (NSString *)idObj;
      const std::string audioInId = [audioBufferId UTF8String];
      // One shared preflight (kind, existence, not empty), the same on both platforms.
      PaOfflineSampleView wholeView;
      if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSpeakerEmbedding, audioInId, -1, -1,
                                                      &wholeView),
                           reject)) {
        return;
      }
      const int inSampleRate = wholeView.sampleRate;
      const int inNumSamples = static_cast<int>(wholeView.count);
      wholeView = PaOfflineSampleView{};

      int rangeStart = -1;
      int rangeEnd = -1;
      if (hasStarts) {
        id startObj = startSamples[i];
        id endObj = endSamples[i];
        const bool startNull = startObj == nil || startObj == [NSNull null];
        const bool endNull = endObj == nil || endObj == [NSNull null];
        if (startNull != endNull) {
          reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
                 [NSString stringWithFormat:
                     @"startSamples[%lu] and endSamples[%lu] must both be provided or both null",
                     (unsigned long)i, (unsigned long)i],
                 nil);
          return;
        }
        if (!startNull) {
          if (![startObj isKindOfClass:[NSNumber class]] ||
              ![endObj isKindOfClass:[NSNumber class]]) {
            reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
                   [NSString stringWithFormat:
                       @"startSamples[%lu] and endSamples[%lu] must be numbers or null",
                       (unsigned long)i, (unsigned long)i],
                   nil);
            return;
          }
          SoSampleRange range;
          range.has = true;
          range.start = [(NSNumber *)startObj doubleValue];
          range.end = [(NSNumber *)endObj doubleValue];
          if (!so_clamp_sample_range(range, inNumSamples, &rangeStart, &rangeEnd)) {
            continue;
          }
        }
      }
      PaOfflineSampleView pcmView;
      std::string sliceErrCode;
      std::string sliceErrMsg;
      if (!pa_acquire_offline_sample_view(audioInId, rangeStart, rangeEnd, &pcmView, &sliceErrCode,
                                          &sliceErrMsg)) {
        // The shared coded error of a failed view (OfflineAudioViewError.h).
        SoRejectIfFailed(so_offline_audio_view_error("SPEAKER_EMBEDDING_BUFFER_NOT_FOUND", audioInId,
                                                     sliceErrCode, sliceErrMsg),
                         reject);
        return;
      }
      if (pcmView.count == 0 || pcmView.data == nullptr) {
        continue;
      }

      std::vector<float> embedding =
          extractor->computeFromSamples(
            pcmView.data, static_cast<int32_t>(pcmView.count), pcmView.sampleRate);
      if (embedding.empty()) {
        RejectComputeFailure(reject, *extractor);
        return;
      }
      embeddings.push_back(std::move(embedding));
    }

    if (embeddings.empty()) {
      resolve(SoValueToNSDictionary(
          sherpaonnx::BuildSpeakerManagerAddJsValue(false, std::vector<float>{})));
      return;
    }

    const size_t dim = embeddings[0].size();
    std::vector<float> flat;
    flat.reserve(dim * embeddings.size());
    for (const auto &emb : embeddings) {
      if (emb.size() != dim) {
        reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
               @"Speaker embedding dimension mismatch during enroll", nil);
        return;
      }
      flat.insert(flat.end(), emb.begin(), emb.end());
    }

    ManagerLease manager = AcquireManagerOrReject(managerIdStr, reject);
    if (!manager) return;
    const bool ok =
        manager->add(nameStr, flat, static_cast<int32_t>(embeddings.size()));
    resolve(SoValueToNSDictionary(sherpaonnx::BuildSpeakerManagerAddJsValue(ok, std::move(flat))));
  } @catch (NSException *exception) {
    reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
           [NSString stringWithFormat:@"Speaker enroll offline failed: %@", exception.reason],
           nil);
  } @catch (...) {
    reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
           [NSString stringWithFormat:@"Speaker enroll offline failed: %@", @"unexpected native error"],
           nil);
  }
  });
}

- (void)labelSpeakerIdentificationOfflineSegments:(NSString *)instanceId
                                        managerId:(NSString *)managerId
                                        audioInId:(NSString *)audioInId
                                     segmentsInId:(NSString *)segmentsInId
                                    segmentsOutId:(NSString *)segmentsOutId
                                        threshold:(double)threshold
                                          resolve:(RCTPromiseResolveBlock)resolve
                                           reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded). Leased here, on the module queue, in
  // call order: a re-init that follows waits for the call (or answers busy), a destroy resolves at
  // once and the engine is released when the call ends.
  ExtractorLease extractorLease = AcquireExtractorOrReject(InstanceIdOf(instanceId), reject);
  if (!extractorLease) return;
  auto extractorRef = std::make_shared<ExtractorLease>(std::move(extractorLease));
  // The manager is only checked here (a blank or unknown id answers before any work); its lease is
  // taken around the one manager call below, never across the compute.
  if (!AcquireManagerOrReject(InstanceIdOf(managerId), reject)) return;
  const std::string managerIdStr = InstanceIdOf(managerId);
  if (audioInId == nil || [audioInId length] == 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT", @"audioInId is required", nil);
    return;
  }
  if (segmentsInId == nil || [segmentsInId length] == 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT", @"segmentsInId is required", nil);
    return;
  }
  if (segmentsOutId == nil || [segmentsOutId length] == 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT", @"segmentsOutId is required", nil);
    return;
  }

  const std::string audioInIdStr = [audioInId UTF8String];
  const std::string segmentsInIdStr = [segmentsInId UTF8String];
  const std::string segmentsOutIdStr = [segmentsOutId UTF8String];

  if (segmentsInIdStr.find("seg_off_") != 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*) for segmentsIn, got: %@", segmentsInId],
           nil);
    return;
  }
  if (segmentsOutIdStr.find("seg_off_") != 0) {
    reject(@"SPEAKER_EMBEDDING_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*) for segmentsOut, got: %@", segmentsOutId],
           nil);
    return;
  }

  // One shared preflight (kind, existence, not empty), the same on both platforms.
  PaOfflineSampleView wholeView;
  if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kSpeakerEmbedding, audioInIdStr, -1, -1,
                                                  &wholeView),
                       reject)) {
    return;
  }
  const int inSampleRate = wholeView.sampleRate;
  const int inNumSamples = static_cast<int>(wholeView.count);
  wholeView = PaOfflineSampleView{};

  std::vector<SegRecord> inputSegments;
  {
    std::lock_guard<std::mutex> lock(g_seg_mutex);
    auto itIn = g_seg_offline.find(segmentsInIdStr);
    if (itIn == g_seg_offline.end() || !itIn->second) {
      reject(@"SPEAKER_EMBEDDING_BUFFER_NOT_FOUND",
             [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsInId],
             nil);
      return;
    }
    inputSegments = itIn->second->segments;

    auto itOut = g_seg_offline.find(segmentsOutIdStr);
    if (itOut == g_seg_offline.end() || !itOut->second) {
      reject(@"SPEAKER_EMBEDDING_BUFFER_NOT_FOUND",
             [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsOutId],
             nil);
      return;
    }
  }
  // The segment output is still empty (shared preflight, SEGMENT_INVALID_STATE otherwise), taken
  // outside the registry lock.
  if (SoRejectIfFailed(so_check_offline_segment_out(so_offline_run::kSpeakerEmbedding, segmentsOutIdStr), reject)) {
    return;
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"speakerEmbedding", instanceId), ^{
    sherpaonnx::SpeakerEmbeddingExtractorWrapper *extractor = extractorRef->get();
    @try {
      std::vector<SegRecord> speechSpans;
      speechSpans.reserve(inputSegments.size());
      for (const auto &seg : inputSegments) {
        if (seg.kind == "speech" && seg.endSample > seg.startSample) {
          speechSpans.push_back(seg);
        }
      }

      if (speechSpans.empty()) {
        {
          std::lock_guard<std::mutex> lock(g_seg_mutex);
          auto itOut = g_seg_offline.find(segmentsOutIdStr);
          if (itOut != g_seg_offline.end() && itOut->second) {
            itOut->second->segments.clear();
          }
        }
        resolve(@{
          @"labeledCount": @0,
          @"unknownCount": @0,
        });
        return;
      }

      std::vector<SegRecord> records;
      records.reserve(speechSpans.size());
      int labeledCount = 0;
      int unknownCount = 0;

      for (const auto &span : speechSpans) {
        SoSampleRange spanRange;
        spanRange.has = true;
        spanRange.start = span.startSample;
        spanRange.end = span.endSample;
        int start = 0;
        int end = 0;
        const bool hasFrames = so_clamp_sample_range(spanRange, inNumSamples, &start, &end);

        PaOfflineSampleView pcmView;
        std::string sliceErrCode;
        std::string sliceErrMsg;
        bool havePcm = false;
        if (hasFrames) {
          if (!pa_acquire_offline_sample_view(audioInIdStr, start, end, &pcmView, &sliceErrCode,
                                              &sliceErrMsg)) {
            // The shared coded error of a failed view (OfflineAudioViewError.h).
            SoRejectIfFailed(so_offline_audio_view_error("SPEAKER_EMBEDDING_BUFFER_NOT_FOUND", audioInIdStr,
                                                         sliceErrCode, sliceErrMsg),
                             reject);
            return;
          }
          havePcm = pcmView.count > 0 && pcmView.data != nullptr;
        }

        std::string speakerName = "";
        if (havePcm) {
          std::vector<float> embedding = extractor->computeFromSamples(
              pcmView.data, static_cast<int32_t>(pcmView.count), inSampleRate);
          if (!embedding.empty()) {
            ManagerLease manager = AcquireManagerOrReject(managerIdStr, reject);
            if (!manager) return;
            std::string name = manager->search(embedding, static_cast<float>(threshold));
            if (!name.empty()) {
              speakerName = name;
              labeledCount++;
            } else {
              unknownCount++;
            }
          } else {
            unknownCount++;
          }
        } else {
          unknownCount++;
        }

        const int64_t durationUs = span.durationUs > 0
            ? span.durationUs
            : seg_frames_to_us(static_cast<int64_t>(span.endSample) - span.startSample, inSampleRate);

        SegRecord r = span;
        if (!speakerName.empty()) {
          NSString *nsSpeaker = [NSString stringWithUTF8String:speakerName.c_str()];
          NSString *escaped = [nsSpeaker stringByReplacingOccurrencesOfString:@"\"" withString:@"\\\""];
          r.payloadJson = std::string("{\"source\":\"sid\",\"speakerName\":\"") + [escaped UTF8String] + "\"}";
        } else {
          r.payloadJson = "{\"source\":\"sid\"}";
        }
        records.push_back(std::move(r));
      }

      {
        std::lock_guard<std::mutex> lock(g_seg_mutex);
        auto itOut = g_seg_offline.find(segmentsOutIdStr);
        if (itOut == g_seg_offline.end() || !itOut->second) {
          reject(@"SPEAKER_EMBEDDING_BUFFER_NOT_FOUND",
                 [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsOutId],
                 nil);
          return;
        }
        itOut->second->segments = std::move(records);
      }

      resolve(@{
        @"labeledCount": @(labeledCount),
        @"unknownCount": @(unknownCount),
      });
    } @catch (NSException *exception) {
      reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
             [NSString stringWithFormat:@"Speaker identification labeling failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"SPEAKER_EMBEDDING_COMPUTE_FAILED",
             [NSString stringWithFormat:@"Speaker identification labeling failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

- (void)destroySpeakerEmbeddingExtractor:(NSString *)instanceId
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
  const SoLifecycleGuard guard{reject, sherpaonnx::kSpeakerEmbeddingCodes, SoLifecycleGuard::Destroy};
  try {
  guard.enqueue(@"speakerEmbedding", ^{
  // Deferred-free: the id is gone at once (a new use is SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND), the
  // speaker identification live pipeline stops, and the engine is released when its last running
  // use ends. Never waits, never busy; an unknown id resolves, a blank id is
  // SPEAKER_EMBEDDING_INVALID_ARGUMENT.
  const std::string iid = InstanceIdOf(instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  if (!SoRemoveOrReject(reject, sherpaonnx::kSpeakerEmbeddingCodes, sherpaonnx::SpeakerEmbeddingExtractors(), iid,
                        [&] {
        sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationPipelines().stopActive(iid);
        sherpaonnx::SpeakerEmbeddingRuns().StopAll(iid);
      }, &status)) {
    return;
  }
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    SoRejectInitError(reject, sherpaonnx::kSpeakerEmbeddingCodes,
                           sherpaonnx::SoRegistryError(status, "speaker embedding extractor", iid));
    return;
  }
  sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationForgetInstance(iid);
  resolve(nil);
  });
  } catch (...) {
    guard.rejectException();
  }
}

- (void)createSpeakerEmbeddingManager:(NSString *)managerId
                                  dim:(double)dim
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  const SoLifecycleGuard guard{reject, sherpaonnx::kSpeakerEmbeddingManagerCodes, SoLifecycleGuard::Init};
  try {
  const std::string mid = InstanceIdOf(managerId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(mid); invalid.failed()) {
    RejectSpeakerEmbeddingManagerInit(reject, invalid);
    return;
  }
  // A converter only: the dimension is an option of the shared Resolve (a whole number of at
  // least 1), the registry re-inits the manager id like an extractor id.
  sherpaonnx::OptionMap optionMap;
  optionMap["dim"] = sherpaonnx::OptionValue::Number(dim);
  guard.enqueue(@"speakerEmbedding", ^{
  sherpaonnx::SpeakerEmbeddingManagerConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolveSpeakerEmbeddingManagerInit(optionMap, {}, &config);
  sherpaonnx::SpeakerEmbeddingManagerLoadResult load;
  if (!error.failed()) {
    error = sherpaonnx::SoReinitGuarded(
        sherpaonnx::SpeakerEmbeddingManagers(), "speaker embedding manager", mid,
        [&](sherpaonnx::SpeakerEmbeddingManagerWrapper &engine) {
          load = sherpaonnx::LoadSpeakerEmbeddingManager(engine, config);
          return load.success;
        },
        [&] { sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationStopForManager(mid); }, [&] { return sherpaonnx::SpeakerEmbeddingManagerLoadError(load); });
  }
  if (error.failed()) {
    RejectSpeakerEmbeddingManagerInit(reject, error);
    return;
  }
  resolve(@{ @"success": @YES });
  });
  } catch (...) {
    guard.rejectException();
  }
}

- (void)speakerEmbeddingManagerAdd:(NSString *)managerId
                              name:(NSString *)name
                        embeddings:(NSArray *)embeddings
                             count:(double)count
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
  ManagerLease manager = AcquireManagerOrReject(InstanceIdOf(managerId), reject);
  if (!manager) return;
  if (name == nil) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"name is required", nil);
    return;
  }
  const int32_t countInt = (int32_t)count;
  @try {
    auto flat = NSArrayToFloatVector(embeddings);
    const bool ok = manager->add(std::string([name UTF8String]), flat, countInt);
    resolve(SoValueToNSDictionary(sherpaonnx::BuildSpeakerManagerAddJsValue(ok, std::nullopt)));
  } @catch (NSException *e) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED",
           [NSString stringWithFormat:@"Speaker manager add failed: %@", e.reason], nil);
  } @catch (...) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"Speaker manager add failed", nil);
  }
}

- (void)speakerEmbeddingManagerRemove:(NSString *)managerId
                                 name:(NSString *)name
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  ManagerLease manager = AcquireManagerOrReject(InstanceIdOf(managerId), reject);
  if (!manager) return;
  if (name == nil) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"name is required", nil);
    return;
  }
  bool ok = manager->remove(std::string([name UTF8String]));
  resolve(@{ @"ok": @(ok) });
}

- (void)speakerEmbeddingManagerSearch:(NSString *)managerId
                           embedding:(NSArray *)embedding
                           threshold:(double)threshold
                             resolve:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
  ManagerLease manager = AcquireManagerOrReject(InstanceIdOf(managerId), reject);
  if (!manager) return;
  auto emb = NSArrayToFloatVector(embedding);
  std::string name = manager->search(emb, static_cast<float>(threshold));
  resolve(@{
    @"name": [NSString stringWithUTF8String:name.c_str()] ?: @""
  });
}

- (void)speakerEmbeddingManagerVerify:(NSString *)managerId
                                 name:(NSString *)name
                           embedding:(NSArray *)embedding
                           threshold:(double)threshold
                             resolve:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
  ManagerLease manager = AcquireManagerOrReject(InstanceIdOf(managerId), reject);
  if (!manager) return;
  if (name == nil) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"name is required", nil);
    return;
  }
  auto emb = NSArrayToFloatVector(embedding);
  bool ok = manager->verify(std::string([name UTF8String]), emb, static_cast<float>(threshold));
  resolve(@{ @"ok": @(ok) });
}

- (void)speakerEmbeddingManagerContains:(NSString *)managerId
                                   name:(NSString *)name
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
  ManagerLease manager = AcquireManagerOrReject(InstanceIdOf(managerId), reject);
  if (!manager) return;
  if (name == nil) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"name is required", nil);
    return;
  }
  bool ok = manager->contains(std::string([name UTF8String]));
  resolve(@{ @"ok": @(ok) });
}

- (void)speakerEmbeddingManagerNumSpeakers:(NSString *)managerId
                                   resolve:(RCTPromiseResolveBlock)resolve
                                    reject:(RCTPromiseRejectBlock)reject
{
  ManagerLease manager = AcquireManagerOrReject(InstanceIdOf(managerId), reject);
  if (!manager) return;
  resolve(@(manager->numSpeakers()));
}

- (void)speakerEmbeddingManagerAllSpeakerNames:(NSString *)managerId
                                       resolve:(RCTPromiseResolveBlock)resolve
                                        reject:(RCTPromiseRejectBlock)reject
{
  ManagerLease manager = AcquireManagerOrReject(InstanceIdOf(managerId), reject);
  if (!manager) return;
  auto names = manager->allSpeakers();
  NSMutableArray *arr = [NSMutableArray arrayWithCapacity:names.size()];
  for (const auto &n : names) {
    [arr addObject:[NSString stringWithUTF8String:n.c_str()] ?: @""];
  }
  resolve(@{ @"names": arr });
}

- (void)speakerEmbeddingManagerGetEmbedding:(NSString *)managerId
                                       name:(NSString *)name
                                    resolve:(RCTPromiseResolveBlock)resolve
                                     reject:(RCTPromiseRejectBlock)reject
{
  ManagerLease manager = AcquireManagerOrReject(InstanceIdOf(managerId), reject);
  if (!manager) return;
  if (name == nil || [name length] == 0) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"name is empty", nil);
    return;
  }
  @try {
    resolve(SoValueToNSDictionary(sherpaonnx::BuildSpeakerEmbeddingJsValue(
        manager->getEmbedding(std::string([name UTF8String])))));
  } @catch (NSException *e) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED",
           [NSString stringWithFormat:@"Speaker embedding lookup failed: %@", e.reason], nil);
  } @catch (...) {
    reject(@"SPEAKER_EMBEDDING_MANAGER_FAILED", @"Speaker embedding lookup failed", nil);
  }
}

- (void)destroySpeakerEmbeddingManager:(NSString *)managerId
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
  const SoLifecycleGuard guard{reject, sherpaonnx::kSpeakerEmbeddingManagerCodes, SoLifecycleGuard::Destroy};
  try {
  guard.enqueue(@"speakerEmbedding", ^{
  // Deferred-free like an extractor: the id is gone at once, the speaker identification live
  // pipelines that label with it stop, and the engine is released when its last running use ends.
  // Never waits, never busy; an unknown id resolves, a blank id is SPEAKER_EMBEDDING_INVALID_ARGUMENT.
  const std::string mid = InstanceIdOf(managerId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  if (!SoRemoveOrReject(reject, sherpaonnx::kSpeakerEmbeddingManagerCodes, sherpaonnx::SpeakerEmbeddingManagers(), mid,
                        [&] { sherpaonnx::speaker_embedding::bridge::SpeakerIdentificationStopForManager(mid); }, &status)) {
    return;
  }
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    SoRejectInitError(reject, sherpaonnx::kSpeakerEmbeddingManagerCodes,
                           sherpaonnx::SoRegistryError(status, "speaker embedding manager", mid));
    return;
  }
  resolve(nil);
  });
  } catch (...) {
    guard.rejectException();
  }
}

@end
