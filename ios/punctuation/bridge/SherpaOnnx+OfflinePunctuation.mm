#import "../../SherpaOnnx.h"
#include "LiveStartCodes.h"
#include "SoReject.h"
#include "../../livePipeline/SoInstancePipelines.h"
#include "ort/ProviderError.h"
#import "../../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-punctuation-init.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"
#include "../pipeline/PunctuationOfflineLivePipelineWorker.h"
#include "../core/PunctuationTextInputNormalization.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

namespace {

static NSString *kPunctErr = @"PUNCTUATION_FAILED";
static NSString *kOomErr = @"PUNCTUATION_OUT_OF_MEMORY";
static NSString *kTxtNotFound = @"TEXT_BUFFER_NOT_FOUND";
static NSString *kTxtKind = @"TEXT_BUFFER_KIND_MISMATCH";
static NSString *kTxtEmpty = @"TEXT_BUFFER_EMPTY";
static NSString *kTxtPop = @"TEXT_ALREADY_POPULATED";

// Instance id -> engine, with leases (common/init/SoEngineRegistry.h): every use below holds a
// lease while it touches the engine; a live pipeline holds one for its run.
sherpaonnx::SoEngineRegistry<sherpaonnx::OfflinePunctuationWrapper> g_punct_offline_engines;
using OfflineLease = sherpaonnx::SoEngineLease<sherpaonnx::OfflinePunctuationWrapper>;

std::string PunctuationInstanceIdOf(NSString *instanceId) {
  return instanceId != nil ? std::string([instanceId UTF8String] ?: "") : std::string();
}

/** Rejects with the code of `error` (the punctuation code row of the shared C++). */
void RejectPunctuation(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kPunctuationCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

/** The lease of `iid`, or none after rejecting PUNCTUATION_INVALID_ARGUMENT / PUNCTUATION_INSTANCE_NOT_FOUND. */
OfflineLease AcquirePunctuationOrReject(const std::string &iid, RCTPromiseRejectBlock reject) {
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  OfflineLease lease = g_punct_offline_engines.acquire(iid, &status);
  if (!lease) RejectPunctuation(reject, sherpaonnx::SoRegistryError(status, "punctuation", iid));
  return lease;
}

}  // namespace

extern "C" void sherpaonnx_punct_offline_invalidate_all(void) {
  g_punct_offline_engines.removeAll();
}

extern "C" bool sherpaonnx_punct_offline_add_punctuation_if_exists(
    const std::string &instanceId,
    const std::string &text,
    std::string *outText) {
  OfflineLease engine = g_punct_offline_engines.acquire(instanceId);
  if (!engine) {
    return false;
  }
  if (outText != nullptr) {
    // Fed as given: callers normalise (the segmentation engine lowercases ASCII, the live
    // pipeline worker applies the resolved textInputNormalization mode).
    const auto result = engine->addPunctuation(text);
    if (!result.success) {
      // Off cpu the segmentation caller ends with PUNCTUATION_PROVIDER_FAILED.
      if (sherpa_onnx::IsProviderFailureMessage(
              sherpa_onnx::RunErrorText(result.errorCode, result.error))) {
        throw std::runtime_error(sherpa_onnx::RunErrorText(result.errorCode, result.error));
      }
      return false;
    }
    *outText = result.text;
  }
  return true;
}

extern "C" bool sherpaonnx_punct_offline_has_instance(
    const std::string &instanceId) {
  return static_cast<bool>(g_punct_offline_engines.acquire(instanceId));
}

namespace {
/** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
SoInstancePipelines &PunctuationLivePipelines() {
  static SoInstancePipelines pipelines;
  return pipelines;
}
}  // namespace

@implementation SherpaOnnx (OfflinePunctuation)

- (void)initializePunctuation:(NSString *)instanceId
                             options:(JS::NativeSherpaOnnx::PunctuationInitBridgeOptions &)options
                             resolve:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  const std::string iid = PunctuationInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kPunctuationCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // The codegen options struct only lives for the duration of this call, so it is converted into
  // owned typed maps here, before the block runs on another queue. A converter only: the keys are
  // the public option names (the envelope plus the rows of punctuation/sherpa-onnx-punctuation-init.h,
  // guarded by jest against the codegen spec); an option the caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  const auto putString = [&](const char *key, NSString *value) {
    if (value != nil) optionMap[key] = sherpaonnx::OptionValue::String([value UTF8String]);
  };
  const auto putNumber = [&](const char *key, std::optional<double> value) {
    if (value.has_value()) optionMap[key] = sherpaonnx::OptionValue::Number(*value);
  };
  putString("initMode", options.initMode());
  putString("modelDir", options.modelDir());
  putString("modelType", options.modelType());
  putString("quantization", options.quantization());
  putNumber("numThreads", options.numThreads());
  putString("provider", options.provider());
  if (const auto debug = options.debug(); debug.has_value()) {
    optionMap["debug"] = sherpaonnx::OptionValue::Bool(*debug);
  }
  sherpaonnx::OptionMap pathMap;
  std::string pathError;
  id pathsRaw = options.modelPaths();
  if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
      !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, &pathMap, &pathError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kPunctuationCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            "modelPaths: " + pathError, "");
    return;
  }

  SherpaOnnxRunModelLifecycle(@"punctuation", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the live pipeline, drain, release, load (common/init/SoEngineRegistry.h).
  sherpaonnx::PunctuationOfflineEngineConfig config;
  sherpaonnx::SoInitError error = sherpaonnx::ResolvePunctuationOfflineInit(optionMap, pathMap, &config);
  sherpaonnx::PunctuationInitializeResult load;
  if (!error.failed()) {
    const sherpaonnx::SoRegistryStatus status = g_punct_offline_engines.reinit(
        iid,
        [&](sherpaonnx::OfflinePunctuationWrapper &engine) {
          load = engine.initialize(config);
          return load.success;
        },
        [&] { PunctuationLivePipelines().stopActive(iid); });
    error = sherpaonnx::SoRegistryError(status, "punctuation", iid, sherpaonnx::PunctuationLoadError(load));
  }
  if (error.failed()) {
    NSLog(@"[SherpaOnnx:init] punctuation-offline init failed: %s", error.message.c_str());
    SherpaRejectInitFailure(reject, sherpaonnx::kPunctuationCodes.codeFor(error.kind), error.message, load.providerReport);
    return;
  }
  NSLog(@"[SherpaOnnx:init] punctuation-offline init ok");
  NSMutableArray *models = [NSMutableArray array];
  for (const auto &m : config.detectedModels) {
    [models addObject:@{
      @"type": [NSString stringWithUTF8String:m.type.c_str()] ?: @"",
      @"modelDir": [NSString stringWithUTF8String:m.modelDir.c_str()] ?: @""
    }];
  }
  resolve(@{
    @"success": @YES,
    @"modelType": [NSString stringWithUTF8String:config.modelType.c_str()] ?: @"",
    @"detectedModels": models,
    @"executionProvider": SherpaExecutionProviderString(load.executionProvider),
    @"providerAttempts": SherpaProviderAttempts(load.providerReport),
  });
    });
}

- (void)punctuateOfflineTextBuffers:(NSString *)instanceId
                   textInBufferId:(NSString *)textInId
                  textOutBufferId:(NSString *)textOutId
               textInputNormalization:(NSString *)textInputNormalization
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  // Leased here, on the module queue: a re-init that follows waits for the run (or answers busy),
  // so the run below, off the module queue, keeps its engine; a destroy resolves at once and the
  // engine is released when this run ends.
  OfflineLease lease = AcquirePunctuationOrReject(PunctuationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  auto engine = std::make_shared<OfflineLease>(std::move(lease));
  SherpaOnnxRunInference(@"punctuation", instanceId, ^{
  if (textInId == nil || [textInId hasPrefix:@"txt_off_"] == NO) {
    reject(kTxtKind, [NSString stringWithFormat:@"Expected txt_off_* for text in, got %@", textInId], nil);
    return;
  }
  if (textOutId == nil || [textOutId hasPrefix:@"txt_off_"] == NO) {
    reject(kTxtKind, [NSString stringWithFormat:@"Expected txt_off_* for text out, got %@", textOutId], nil);
    return;
  }
  std::string plain;
  std::string lang;
  {
    std::string inId = std::string([textInId UTF8String]);
    TxtOfflineTextView view;
    std::string errCode;
    std::string errMsg;
    if (!txt_acquire_offline_text_view(inId, /*allowEmpty=*/false, &view, &errCode, &errMsg)) {
      NSString *c = (errCode == "TEXT_BUFFER_NOT_FOUND") ? kTxtNotFound : kTxtEmpty;
      reject(c, [NSString stringWithUTF8String:errMsg.c_str()], nil);
      return;
    }
    plain.assign(view.data, view.bytes);
    lang = view.lang ? view.lang : "";
  }
  std::string outId = std::string([textOutId UTF8String]);
  {
    std::lock_guard<std::mutex> tlock(g_txt_mutex);
    auto oi = g_txt_offline.find(outId);
    if (oi == g_txt_offline.end() || !oi->second) {
      reject(kTxtNotFound, [NSString stringWithFormat:@"Output buffer not found: %@", textOutId], nil);
      return;
    }
  }
  const std::string normalization =
      punct_text_input_normalization::resolve_mode(textInputNormalization, punct_text_input_normalization::kDefaultInputModeOffline);
  const std::string normalizedPlain =
      punct_text_input_normalization::normalize(plain, normalization);
  CFTimeInterval t0 = CFAbsoluteTimeGetCurrent();
  std::string outText;
  @try {
    const auto result = (*engine)->addPunctuation(normalizedPlain);
    if (!result.success) {
      NSString *msg = result.error.empty()
          ? @"Punctuation failed"
          : [NSString stringWithUTF8String:result.error.c_str()];
      SherpaRejectRun(reject, result.outOfMemory ? kOomErr : kPunctErr, result.errorCode, msg,
                      (*engine)->executionProvider());
      return;
    }
    outText = result.text;
  } @catch (NSException *exception) {
    reject(kPunctErr, [NSString stringWithFormat:@"Punctuation: %@", exception.reason], nil);
    return;
  } @catch (...) {
    reject(kPunctErr, [NSString stringWithFormat:@"Punctuation: %@", @"unexpected native error"], nil);
    return;
  }
  CFTimeInterval t1 = CFAbsoluteTimeGetCurrent();
  double ms = (t1 - t0) * 1000.0;
  std::string perr;
  if (!txt_populate_offline_if_empty(
          outId,
          outText,
          {},
          {},
          {},
          lang,
          "",
          "",
          &perr)) {
    reject(kTxtPop, [NSString stringWithUTF8String:perr.c_str()], nil);
    return;
  }
  resolve(@{@"processingTimeMs" : @(ms)});
  });
}

- (void)punctuateOfflineString:(NSString *)instanceId
                        plain:(NSString *)plain
               textOutBufferId:(NSString *)textOutId
               textInputNormalization:(NSString *)textInputNormalization
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
  // The instance first (blank id, no usable engine: coded), then the arguments.
  OfflineLease lease = AcquirePunctuationOrReject(PunctuationInstanceIdOf(instanceId), reject);
  if (!lease) return;
  if (plain == nil) {
    reject(kPunctErr, @"plain is required", nil);
    return;
  }
  auto engine = std::make_shared<OfflineLease>(std::move(lease));
  SherpaOnnxRunInference(@"punctuation", instanceId, ^{
  if (textOutId == nil || [textOutId hasPrefix:@"txt_off_"] == NO) {
    reject(kTxtKind, [NSString stringWithFormat:@"Expected txt_off_* for text out, got %@", textOutId], nil);
    return;
  }
  std::string outId = std::string([textOutId UTF8String]);
  {
    std::lock_guard<std::mutex> tlock(g_txt_mutex);
    auto oi = g_txt_offline.find(outId);
    if (oi == g_txt_offline.end() || !oi->second) {
      reject(kTxtNotFound, [NSString stringWithFormat:@"Output buffer not found: %@", textOutId], nil);
      return;
    }
  }
  const std::string normalization =
      punct_text_input_normalization::resolve_mode(textInputNormalization, punct_text_input_normalization::kDefaultInputModeOffline);
  const std::string plainStr =
      punct_text_input_normalization::normalize([plain UTF8String], normalization);
  CFTimeInterval t0 = CFAbsoluteTimeGetCurrent();
  std::string outText;
  @try {
    const auto result = (*engine)->addPunctuation(plainStr);
    if (!result.success) {
      NSString *msg = result.error.empty()
          ? @"Punctuation failed"
          : [NSString stringWithUTF8String:result.error.c_str()];
      SherpaRejectRun(reject, result.outOfMemory ? kOomErr : kPunctErr, result.errorCode, msg,
                      (*engine)->executionProvider());
      return;
    }
    outText = result.text;
  } @catch (NSException *exception) {
    reject(kPunctErr, [NSString stringWithFormat:@"Punctuation: %@", exception.reason], nil);
    return;
  } @catch (...) {
    reject(kPunctErr, [NSString stringWithFormat:@"Punctuation: %@", @"unexpected native error"], nil);
    return;
  }
  CFTimeInterval t1 = CFAbsoluteTimeGetCurrent();
  double ms = (t1 - t0) * 1000.0;
  std::string perr;
  if (!txt_populate_offline_if_empty(
          outId,
          outText,
          {},
          {},
          {},
          "",
          "",
          "",
          &perr)) {
    reject(kTxtPop, [NSString stringWithUTF8String:perr.c_str()], nil);
    return;
  }
  resolve(@{@"processingTimeMs" : @(ms)});
  });
}

- (void)destroyPunctuation:(NSString *)instanceId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxRunModelLifecycle(@"punctuation", ^{
  // Deferred-free: the id is gone at once (a new use is PUNCTUATION_INSTANCE_NOT_FOUND), the live
  // pipeline stops, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is PUNCTUATION_INVALID_ARGUMENT.
  const std::string iid = PunctuationInstanceIdOf(instanceId);
  const sherpaonnx::SoRegistryStatus status =
      g_punct_offline_engines.remove(iid, [&] { PunctuationLivePipelines().stopActive(iid); });
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    RejectPunctuation(reject, sherpaonnx::SoRegistryError(status, "punctuation", iid));
    return;
  }
  resolve(nil);
    });
}

- (void)startPunctuationOfflineLivePipeline:(NSString *)instanceId
                          textInLiveBufferId:(NSString *)textInLiveBufferId
                         textOutLiveBufferId:(NSString *)textOutLiveBufferId
                                     options:(JS::NativeSherpaOnnx::SpecStartPunctuationOfflineLivePipelineOptions &)options
                                     resolve:(RCTPromiseResolveBlock)resolve
                                      reject:(RCTPromiseRejectBlock)reject
{
  // The codegen options struct only lives for the duration of this call, so
  // copy every field into an owned local before the block runs on another queue.
  NSString *attachedSegmentationEngineId = options.attachedSegmentationEngineId();
  NSString *segmentLiveBufferId = options.segmentLiveBufferId();
  NSString *textInputNormalizationOption = options.textInputNormalization();

  SherpaOnnxRunPipelineStart(@"punctuation", @"PUNCTUATION_PIPELINE_FAILED", reject, ^{
  // The instance first (blank id, no usable engine: coded): its engine, leased for the whole run
  // of the pipeline. A re-init or destroy of the id stops the pipeline (the registry's quiesce
  // step) and the engine is released when it ended.
  // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
  // it can never miss the pipeline (common/SoStartReservations.h).
  const std::string instanceIdStr = PunctuationInstanceIdOf(instanceId);
  auto reservation = PunctuationLivePipelines().reserve(instanceIdStr);
  OfflineLease engine = AcquirePunctuationOrReject(instanceIdStr, reject);
  if (!engine) return;

  if (attachedSegmentationEngineId == nil || [attachedSegmentationEngineId length] == 0) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.attachedSegmentationEngineId is required", nil);
    return;
  }

  if (segmentLiveBufferId == nil || [segmentLiveBufferId length] == 0) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.segmentLiveBufferId is required", nil);
    return;
  }

  std::string textInIdStr = (textInLiveBufferId ? [textInLiveBufferId UTF8String] : "");
  std::string textOutIdStr = (textOutLiveBufferId ? [textOutLiveBufferId UTF8String] : "");
  std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
  std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];
  const std::string textInputNormalizationMode =
      punct_text_input_normalization::resolve_mode(textInputNormalizationOption, punct_text_input_normalization::kDefaultInputModeOffline);

  // Buffers, in one shared check (lookup, kind, state; no cursor: the worker reads committed
  // segments). In-roles first: text in, segment in, text out.
  const BufSpec specs[] = {
    {sobuf::BufKind::LiveText, sobuf::Role::In, sobuf::Need::Recording},
    {sobuf::BufKind::LiveSeg, sobuf::Role::In, sobuf::Need::Any},
    {sobuf::BufKind::LiveText, sobuf::Role::Out, sobuf::Need::Recording},
  };
  const std::string ids[] = {textInIdStr, segmentBufferIdStr, textOutIdStr};
  StartLease lease;
  if (SoRejectIfFailed(
          buf_acquire_start(so_start_codes::kPunctuation, specs, ids, 3, &lease),
          reject)) {
    return;
  }

  try {
    if (!PunctuationLivePipelines().replaceActive(instanceIdStr)) {
      // The old pipeline still runs after the wait: do not run a second one on the same engine.
      reject(@"PUNCTUATION_PIPELINE_ALREADY_RUNNING",
             [NSString stringWithFormat:@"Punctuation pipeline already running for instance: %@ (the previous one did not stop in time)", instanceId],
             nil);
      return;
    }
    std::string pipelineId = std::string("punct_offline_live_") +
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());

    auto worker = std::make_shared<PunctuationOfflineLivePipelineWorker>(
      pipelineId,
      attachedEngineIdStr,
      lease.liveText(0),
      segmentBufferIdStr,
      lease.liveText(2),
      std::move(engine),
      textInputNormalizationMode
    );

    // A start() that throws leaves no registered pipeline behind.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
    if (!reservation.commit(pipelineId)) {
      // A destroy or re-init of the id ran since the start began and may have missed the worker.
      so_stop_pipeline_for_replace(pipelineId, worker);
      RejectPunctuation(reject, sherpaonnx::SoRegistryError(sherpaonnx::SoRegistryStatus::kNotFound, "punctuation", instanceIdStr));
      return;
    }

    resolve(@{ @"pipelineId": [NSString stringWithUTF8String:pipelineId.c_str()] ?: @"" });
  } catch (const std::exception &e) {
    NSString *msg = [NSString stringWithUTF8String:e.what()] ?: @"Failed to start live offline punctuation pipeline";
    reject(dynamic_cast<const std::bad_alloc *>(&e) != nullptr ? kOomErr : kPunctErr, msg, nil);
  } catch (...) {
    reject(kPunctErr, @"Failed to start live offline punctuation pipeline", nil);
  }
  });
}

@end
