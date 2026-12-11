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
#include "sherpa-onnx-validate-punctuation.h"
#include "../../pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "../../pipeline/core/SherpaOnnx+StreamingPipeline.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"
#include "../pipeline/PunctuationOfflineLivePipelineWorker.h"
#include "../core/PunctuationBridgeState.h"
#include "../core/PunctuationTextInputNormalization.hpp"

#include <CoreFoundation/CoreFoundation.h>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

static NSString *kInitErr = @"PUNCTUATION_INIT_FAILED";
static NSString *kPunctErr = @"PUNCTUATION_FAILED";
static NSString *kOomErr = @"PUNCTUATION_OUT_OF_MEMORY";
static NSString *kNotFound = @"PUNCTUATION_INSTANCE_NOT_FOUND";
static NSString *kInvalidArg = @"PUNCTUATION_INVALID_ARGUMENT";
static NSString *kTxtNotFound = @"TEXT_BUFFER_NOT_FOUND";
static NSString *kTxtKind = @"TEXT_BUFFER_KIND_MISMATCH";
static NSString *kTxtEmpty = @"TEXT_BUFFER_EMPTY";
static NSString *kTxtPop = @"TEXT_ALREADY_POPULATED";

static void FillPunctuationModelPathsFromDict(
    NSDictionary *dict,
    sherpaonnx::PunctuationModelPaths &paths) {
  if (![dict isKindOfClass:[NSDictionary class]]) {
    return;
  }
  std::map<std::string, std::string> pathMap;
  for (NSString *key in dict) {
    id value = dict[key];
    if ([value isKindOfClass:[NSString class]] && [(NSString *)value length] > 0) {
      pathMap[std::string([key UTF8String])] = std::string([(NSString *)value UTF8String]);
    }
  }
  sherpaonnx::FillPunctuationModelPathsFromStringMap(pathMap, paths);
}

struct PunctuationInitScalars {
  int32_t numThreads = 1;
  bool debug = false;
  std::string provider = "cpu";
};

static PunctuationInitScalars ParsePunctuationInitScalars(
    const JS::NativeSherpaOnnx::PunctuationInitBridgeOptions &options) {
  PunctuationInitScalars scalars;
  auto numThreads = options.numThreads();
  if (numThreads.has_value()) {
    scalars.numThreads = MAX(1, (int32_t)numThreads.value());
  }
  auto debug = options.debug();
  if (debug.has_value()) {
    scalars.debug = debug.value();
  }
  NSString *provider = options.provider();
  if (provider != nil && provider.length > 0) {
    scalars.provider = std::string([provider UTF8String]);
  }
  return scalars;
}

}  // namespace

extern "C" void sherpaonnx_punct_offline_invalidate_all(void) {
  std::lock_guard<std::mutex> lock(
      sherpaonnx::punctuation::bridge::g_punct_offline_mutex);
  sherpaonnx::punctuation::bridge::g_punct_offline_instances.clear();
}

extern "C" bool sherpaonnx_punct_offline_add_punctuation_if_exists(
    const std::string &instanceId,
    const std::string &text,
    std::string *outText) {
  auto state =
      sherpaonnx::punctuation::bridge::LookupOfflinePunctuation(instanceId);
  if (!state || !state->isReady()) {
    return false;
  }
  if (outText != nullptr) {
    // Fed as given: callers normalise (the segmentation engine lowercases ASCII, the live
    // pipeline worker applies the resolved textInputNormalization mode).
    const auto result = state->wrapper->addPunctuation(text);
    if (!result.success) {
      // Off cpu the live pipeline ends with PUNCTUATION_PROVIDER_FAILED.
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
  auto state =
      sherpaonnx::punctuation::bridge::LookupOfflinePunctuation(instanceId);
  return state && state->isReady();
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
    // The codegen options struct only lives for the duration of this call, so
    // copy every field into an owned local before the block runs on another queue.
    NSString *initModeValue = options.initMode();
    NSString *modelType = options.modelType();
    id pathsRaw = options.modelPaths();
    NSString *modelDir = options.modelDir();
    const PunctuationInitScalars scalars = ParsePunctuationInitScalars(options);

    SherpaOnnxRunModelLifecycle(@"punctuation", ^{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"PUNCTUATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  NSString *initMode = initModeValue;
  if (initMode == nil || [initMode length] == 0) {
    initMode = @"auto";
  }
  const bool isCustomInit = [initMode isEqualToString:@"custom"];
  std::string idStr = [instanceId UTF8String];

  @try {
    std::string ctPath;
    NSMutableArray *models = [NSMutableArray array];

    if (isCustomInit) {
      if (modelType == nil || [modelType length] == 0 || [modelType isEqualToString:@"auto"]) {
        reject(kInitErr, @"modelType is required for initMode custom", nil);
        return;
      }
      NSString *req = [[modelType stringByTrimmingCharactersInSet:
          [NSCharacterSet whitespaceAndNewlineCharacterSet]] lowercaseString];
      if (![req isEqualToString:@"ct_transformer"]) {
        reject(kInitErr,
               [NSString stringWithFormat:@"Unsupported modelType for offline engine: %@", modelType],
               nil);
        return;
      }
      NSDictionary *pathsDict =
          [pathsRaw isKindOfClass:[NSDictionary class]] ? (NSDictionary *)pathsRaw : nil;
      if (pathsDict == nil || pathsDict.count == 0) {
        reject(kInitErr, @"modelPaths is required for initMode custom", nil);
        return;
      }

      sherpaonnx::PunctuationModelPaths paths;
      FillPunctuationModelPathsFromDict(pathsDict, paths);
      auto validation = sherpaonnx::ValidatePunctuationPaths(
          sherpaonnx::PunctuationModelKind::kCtTransformer,
          paths,
          "custom");
      if (!validation.ok) {
        NSString *msg = validation.error.empty()
            ? @"Punctuation: custom path validation failed"
            : [NSString stringWithUTF8String:validation.error.c_str()];
        reject(kInitErr, msg, nil);
        return;
      }
      ctPath = paths.ct_transformer;
      [models addObject:@{@"type": @"ct_transformer", @"modelDir": @"custom"}];
    } else {
      if (modelDir == nil || [modelDir length] == 0) {
        reject(kInitErr, @"modelDir is required for initMode auto", nil);
        return;
      }
      if (modelType != nil) {
        NSString *trimmed =
            [modelType stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
        NSString *req = [trimmed lowercaseString];
        if (!([req isEqualToString:@"auto"] || [req isEqualToString:@"ct_transformer"])) {
          reject(kInitErr,
                 [NSString stringWithFormat:@"Unsupported modelType for offline engine: %@", modelType],
                 nil);
          return;
        }
      }
      std::string dirStr = [modelDir UTF8String];
      auto det = sherpaonnx::DetectPunctuationModel(
          std::optional<std::string>(dirStr),
          std::nullopt,
          "ct_transformer");
      if (!det.ok) {
        NSString *msg = det.error.empty()
            ? @"Punctuation: model is not a valid offline CT-Transformer layout"
            : [NSString stringWithUTF8String:det.error.c_str()];
        reject(kInitErr, msg, nil);
        return;
      }
      if (det.selectedKind != sherpaonnx::PunctuationModelKind::kCtTransformer) {
        reject(kInitErr, @"Offline punctuation requires ct_transformer (native detect mismatch)", nil);
        return;
      }
      if (det.paths.ct_transformer.empty()) {
        reject(kInitErr, @"Punctuation: missing ct_transformer onnx path", nil);
        return;
      }
      ctPath = det.paths.ct_transformer;
      for (const auto &m : det.detectedModels) {
        [models addObject:@{
          @"type": [NSString stringWithUTF8String:m.type.c_str()] ?: @"",
          @"modelDir": [NSString stringWithUTF8String:m.modelDir.c_str()] ?: @""
        }];
      }
    }

    if (ctPath.empty()) {
      reject(kInitErr, @"Punctuation: missing ct_transformer onnx path", nil);
      return;
    }

    auto wrapper = std::make_shared<sherpaonnx::OfflinePunctuationWrapper>();
    const auto init = wrapper->initialize(
        ctPath, scalars.numThreads, scalars.provider, scalars.debug);
    if (!init.success) {
      NSLog(@"[SherpaOnnx:init] punctuation-offline wrapper init failed: %s",
            init.error.c_str());
      NSString *msg = init.error.empty()
          ? @"OfflinePunctuationWrapper::initialize failed"
          : [NSString stringWithUTF8String:init.error.c_str()];
      if (init.outOfMemory) {
        SherpaRejectOutOfMemory(reject, kOomErr, msg, init.providerReport);
      } else {
        SherpaRejectInit(reject, kInitErr, msg, init.providerReport);
      }
      return;
    }
    auto state =
        std::make_shared<sherpaonnx::punctuation::bridge::OfflinePunctuationInstanceState>();
    state->wrapper = std::move(wrapper);
    sherpaonnx::punctuation::bridge::RemoveOfflinePunctuation(idStr);
    {
      std::lock_guard<std::mutex> lock(
          sherpaonnx::punctuation::bridge::g_punct_offline_mutex);
      sherpaonnx::punctuation::bridge::g_punct_offline_instances[idStr] = state;
    }
    NSLog(@"[SherpaOnnx:init] punctuation-offline wrapper init ok");

    resolve(@{
      @"success": @YES,
      @"modelType": @"ct_transformer",
      @"detectedModels": models,
      @"executionProvider": SherpaExecutionProviderString(init.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(init.providerReport),
    });
  } @catch (NSException *exception) {
    reject(kInitErr, [NSString stringWithFormat:@"Offline punctuation init: %@", exception.reason], nil);
  } @catch (...) {
    reject(kInitErr, [NSString stringWithFormat:@"Offline punctuation init: %@", @"unexpected native error"], nil);
  }
    });
}

- (void)punctuateOfflineTextBuffers:(NSString *)instanceId
                   textInBufferId:(NSString *)textInId
                  textOutBufferId:(NSString *)textOutId
               textInputNormalization:(NSString *)textInputNormalization
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"PUNCTUATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  std::string iid = [instanceId UTF8String];
  auto state = sherpaonnx::punctuation::bridge::LookupOfflinePunctuation(iid);
  if (!state || !state->isReady()) {
    reject(kNotFound, [NSString stringWithFormat:@"Offline punctuation instance not found: %@", instanceId], nil);
    return;
  }
  // Looked up above, on the module queue, so a destroy that follows this call cannot pull the
  // instance away; our reference keeps the engine alive during the run, which is off the module queue.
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
      punct_text_input_normalization::resolve_mode(textInputNormalization, "none");
  const std::string normalizedPlain =
      punct_text_input_normalization::normalize(plain, normalization);
  CFTimeInterval t0 = CFAbsoluteTimeGetCurrent();
  std::string outText;
  @try {
    const auto result = state->wrapper->addPunctuation(normalizedPlain);
    if (!result.success) {
      NSString *msg = result.error.empty()
          ? @"Punctuation failed"
          : [NSString stringWithUTF8String:result.error.c_str()];
      SherpaRejectRun(reject, result.outOfMemory ? kOomErr : kPunctErr, result.errorCode, msg,
                      state->wrapper->executionProvider());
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"PUNCTUATION_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (plain == nil) {
    reject(kPunctErr, @"plain is required", nil);
    return;
  }
  std::string iid = [instanceId UTF8String];
  auto state = sherpaonnx::punctuation::bridge::LookupOfflinePunctuation(iid);
  if (!state || !state->isReady()) {
    reject(kNotFound, [NSString stringWithFormat:@"Offline punctuation instance not found: %@", instanceId], nil);
    return;
  }
  // Looked up above, on the module queue, so a destroy that follows this call cannot pull the
  // instance away; our reference keeps the engine alive during the run, which is off the module queue.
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
      punct_text_input_normalization::resolve_mode(textInputNormalization, "none");
  const std::string plainStr =
      punct_text_input_normalization::normalize([plain UTF8String], normalization);
  CFTimeInterval t0 = CFAbsoluteTimeGetCurrent();
  std::string outText;
  @try {
    const auto result = state->wrapper->addPunctuation(plainStr);
    if (!result.success) {
      NSString *msg = result.error.empty()
          ? @"Punctuation failed"
          : [NSString stringWithUTF8String:result.error.c_str()];
      SherpaRejectRun(reject, result.outOfMemory ? kOomErr : kPunctErr, result.errorCode, msg,
                      state->wrapper->executionProvider());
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
  if (instanceId == nil || [instanceId length] == 0) {
    resolve(nil);
    return;
  }
  std::string iid = [instanceId UTF8String];
  sherpaonnx::punctuation::bridge::RemoveOfflinePunctuation(iid);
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
  if (instanceId == nil || [instanceId length] == 0) {
    reject(kInvalidArg, @"instanceId is required", nil);
    return;
  }

  if (attachedSegmentationEngineId == nil || [attachedSegmentationEngineId length] == 0) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.attachedSegmentationEngineId is required", nil);
    return;
  }

  if (segmentLiveBufferId == nil || [segmentLiveBufferId length] == 0) {
    reject(@"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", @"PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: options.segmentLiveBufferId is required", nil);
    return;
  }

  std::string instanceIdStr = [instanceId UTF8String];
  std::string textInIdStr = (textInLiveBufferId ? [textInLiveBufferId UTF8String] : "");
  std::string textOutIdStr = (textOutLiveBufferId ? [textOutLiveBufferId UTF8String] : "");
  std::string attachedEngineIdStr = [attachedSegmentationEngineId UTF8String];
  std::string segmentBufferIdStr = [segmentLiveBufferId UTF8String];
  const std::string textInputNormalizationMode =
      punct_text_input_normalization::resolve_mode(textInputNormalizationOption, "none");

  {
    auto state =
        sherpaonnx::punctuation::bridge::LookupOfflinePunctuation(instanceIdStr);
    if (!state || !state->isReady()) {
      reject(kNotFound,
             [NSString stringWithFormat:@"Offline punctuation instance not found: %@", instanceId],
             nil);
      return;
    }
  }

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
    if (!PunctuationLivePipelines().stopActive(instanceIdStr)) {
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
      instanceIdStr,
      textInputNormalizationMode
    );

    // A start() that throws leaves no registered pipeline behind.
    so_register_and_start_streaming_pipeline(self, pipelineId, worker);
    PunctuationLivePipelines().track(instanceIdStr, pipelineId);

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
