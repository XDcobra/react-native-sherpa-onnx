#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "ImageRegistry.h"
#include "OcrCapabilities.h"
#include "OcrDetect.h"
#include "OcrEngine.h"
#include "OcrRunTracker.h"
#include "sherpa-onnx-ocr-init.h"
#include "init/SoEngineRegistry.h"
#include "SoOptionMap.h"
#include "../core/OcrBridgeState.h"
#include "OcrTextPopulate.h"
#include "OcrTypes.h"
#include "../../detect/native/sherpa-onnx-public-language-row-bridge.h"
#import "../../detect/native/sherpa-onnx-paths-dict-bridge.h"
#include "sherpa-onnx-model-path-fill.h"
#include "../../../android/src/main/cpp/jni/model_detect/common/sherpa-onnx-model-detect.h"
#include "../../../android/src/main/cpp/jni/model_detect/common/sherpa-onnx-validate-custom.h"
#include "TextRegistry.h"

#include <map>
#include <mutex>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "SoCancel.h"
#include "SoObjC.h"

using sherpa_onnx::image::ImageRegistry;
using sherpa_onnx::ocr::CapabilitiesForFamily;
using sherpa_onnx::ocr::DetectOcrModel;
using sherpa_onnx::ocr::GranularityName;
using sherpa_onnx::ocr::OcrEngine;
using sherpa_onnx::ocr::OcrGranularity;
using sherpa_onnx::ocr::OcrSpanLevel;

namespace {

std::mutex g_ocr_emit_mutex;

static NSString *kOcrInvalidArg = @"OCR_INVALID_ARGUMENT";
static NSString *kOcrInternal = @"OCR_INTERNAL_ERROR";
static NSString *kOcrCancelled = @"OCR_CANCELLED";
static NSString *kOcrRecognizeFailed = @"OCR_RECOGNIZE_FAILED";
static NSString *kOcrAlreadyPopulated = @"OCR_ALREADY_POPULATED";

static void EmitOcrProgress(SherpaOnnx *bridge, NSString *operationId, int done,
                            int total, NSString *phase, int frameIndex,
                            int frameCount) {
  if (operationId.length == 0 || bridge == nil) return;
  std::lock_guard<std::mutex> lock(g_ocr_emit_mutex);
  [bridge sendEventWithName:@"SherpaOnnxOcrProgress"
                       body:@{
                         @"operationId" : operationId,
                         @"done" : @(done),
                         @"total" : @(total),
                         @"phase" : phase ?: @"recognize",
                         @"frameIndex" : @(frameIndex),
                         @"frameCount" : @(frameCount),
                       }];
}


static OcrGranularity ParseGranularity(NSString *raw) {
  if ([raw isEqualToString:@"word"]) return OcrGranularity::kWord;
  if ([raw isEqualToString:@"block"]) return OcrGranularity::kBlock;
  return OcrGranularity::kLine;
}

using OcrLease = sherpaonnx::SoEngineLease<sherpa_onnx::ocr::OcrEngine>;

/** Rejects with the code of `error` (the OCR code row of the shared C++). */
static void RejectOcr(RCTPromiseRejectBlock reject, const sherpaonnx::SoInitError &error) {
  reject([NSString stringWithUTF8String:sherpaonnx::kOcrCodes.codeFor(error.kind)],
         [NSString stringWithUTF8String:error.message.c_str()], nil);
}

}  // namespace

@implementation SherpaOnnx (OCR)

- (void)detectOcrModel:(NSString *)modelDir
             modelType:(NSString *)modelType
          quantization:(NSString *)quantization
               resolve:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject {
  SherpaOnnxRunDetect( ^{
  @try {
    const std::string type =
        (modelType != nil && modelType.length > 0) ? [modelType UTF8String]
                                                   : "auto";
    const std::string quant =
        (quantization != nil && quantization.length > 0)
            ? [quantization UTF8String]
            : "";
    auto detect =
        DetectOcrModel(modelDir ? [modelDir UTF8String] : "", type, quant);
    NSDictionary *paths = sherpaonnx::detect::bridge::PathsMapToNSDictionary(
        sherpaonnx::OcrModelPathsToStringMap(detect.paths));
    NSMutableArray *sources = [NSMutableArray array];
    for (const auto &src : detect.detectionSources) {
      [sources addObject:[NSString stringWithUTF8String:src.c_str()] ?: @""];
    }
    NSMutableArray *detectedModels = [NSMutableArray array];
    for (const auto &m : detect.detectedModels) {
      [detectedModels addObject:@{
        @"type" : [NSString stringWithUTF8String:m.type.c_str()] ?: @"",
        @"modelDir" : [NSString stringWithUTF8String:m.modelDir.c_str()] ?: @"",
      }];
    }
    NSMutableDictionary *out = [@{
      @"success" : @(detect.ok),
      @"hasDet" : @(detect.hasDet),
      @"hasRec" : @(detect.hasRec),
      @"hasCls" : @(detect.hasCls),
      @"hasRecYml" : @(detect.hasRecYml),
      @"detectionSources" : sources,
      @"detectedModels" : detectedModels,
    } mutableCopy];
    if (paths != nil) {
      out[@"paths"] = paths;
    }
    if (!detect.modelType.empty()) {
      out[@"modelType"] =
          [NSString stringWithUTF8String:detect.modelType.c_str()];
      out[@"family"] = [NSString stringWithUTF8String:detect.family.c_str()];
    }
    if (!detect.quantization.empty()) {
      out[@"quantization"] =
          [NSString stringWithUTF8String:detect.quantization.c_str()];
    }
    if (!detect.sizeTier.empty()) {
      out[@"sizeTier"] =
          [NSString stringWithUTF8String:detect.sizeTier.c_str()];
    }
    if (!detect.languages.empty()) {
      std::vector<sherpaonnx::PublicLanguageRow> rows;
      rows.reserve(detect.languages.size());
      for (const auto &lang : detect.languages) {
        rows.push_back(
            sherpaonnx::PublicLanguageRow{lang.iso6391Hint, lang.id});
      }
      out[@"languages"] =
          sherpaonnx::detect::bridge::PublicLanguageRowsToNSArray(rows);
    }
    if (!detect.errorCode.empty()) {
      out[@"errorCode"] = [NSString stringWithUTF8String:detect.errorCode.c_str()];
    }
    if (!detect.errorMessage.empty()) {
      NSString *msg =
          [NSString stringWithUTF8String:detect.errorMessage.c_str()];
      out[@"errorMessage"] = msg;
      out[@"error"] = msg;
    }
    resolve(out);
  } @catch (NSException *ex) {
    reject(kOcrInternal, ex.reason, nil);
  } @catch (...) {
    reject(kOcrInternal, @"unexpected native error", nil);
  }
  });
}

- (void)initializeOcr:(NSString *)instanceId
              options:(NSDictionary *)options
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject {
  reject = SherpaInitReject(reject);
  const std::string iid = OcrInstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kOcrCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // A converter only: the keys are the public option names (the envelope plus the rows of
  // ocr/sherpa-onnx-ocr-init.h, guarded by jest against the codegen spec); an option the caller did
  // not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  std::string convertError;
  if (!SoOptionMapFromDictionary(options, &optionMap, &convertError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kOcrCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            convertError, "");
    return;
  }
  sherpaonnx::OptionMap pathMap;
  id pathsRaw = options[@"modelPaths"];
  if ([pathsRaw isKindOfClass:[NSDictionary class]] &&
      !SoOptionMapFromDictionary((NSDictionary *)pathsRaw, &pathMap, &convertError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kOcrCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            "modelPaths: " + convertError, "");
    return;
  }

  SherpaOnnxRunModelLifecycle(@"ocr", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, stop the recognize runs, drain, release, load (common/init/SoEngineRegistry.h).
  @try {
    sherpa_onnx::ocr::OcrEngineConfig config;
    sherpaonnx::SoInitError error = sherpaonnx::ResolveOcrInit(optionMap, pathMap, &config);
    sherpa_onnx::ocr::OcrInitializeResult load;
    if (!error.failed()) {
      const sherpaonnx::SoRegistryStatus status = OcrEngines().reinit(
          iid,
          [&](OcrEngine &engine) {
            load = engine.Initialize(config);
            return load.success;
          },
          [&] { sherpa_onnx::ocr::OcrRuns().StopAll(iid); });
      error = sherpaonnx::SoRegistryError(status, "OCR", iid, sherpaonnx::OcrLoadError(load));
    }
    if (error.failed()) {
      RCTLogWarn(@"[SherpaOnnx:ocr] initializeOcr failed: %s", error.message.c_str());
      SherpaRejectInitFailure(reject, sherpaonnx::kOcrCodes.codeFor(error.kind), error.message, load.providerReport);
      return;
    }
    NSString *family = [NSString stringWithUTF8String:config.modelType.c_str()] ?: @"";
    auto caps = CapabilitiesForFamily(config.modelType);
    NSMutableArray *tasks = [NSMutableArray array];
    for (const auto &task : caps.tasks) {
      [tasks addObject:[NSString stringWithUTF8String:task.c_str()]];
    }
    NSMutableArray *granularities = [NSMutableArray array];
    for (const auto g : caps.granularities) {
      [granularities addObject:[NSString stringWithUTF8String:GranularityName(g)]];
    }
    resolve(@{
      @"instanceId" : instanceId ?: @"",
      @"modelType" : family,
      @"tasks" : tasks,
      @"granularities" : granularities,
      @"supportsCrop" : @(caps.supports_crop),
      @"producesElements" : @(caps.produces_elements),
      @"executionProvider" : SherpaExecutionProviderString(load.executionProvider),
      @"providerAttempts" : SherpaProviderAttempts(load.providerReport),
    });
  } @catch (NSException *ex) {
    SherpaRejectInitFailure(reject, sherpaonnx::kOcrCodes.codeFor(sherpaonnx::SoInitErrorKind::kLoad),
                            [ex.reason UTF8String] ?: "OCR load failed", "");
  } @catch (...) {
    SherpaRejectInitFailure(reject, sherpaonnx::kOcrCodes.codeFor(sherpaonnx::SoInitErrorKind::kLoad),
                            "unexpected native error", "");
  }
  });
}

- (void)ocrRecognize:(NSString *)instanceId
       imageBufferId:(NSString *)imageBufferId
     textOutBufferId:(NSString *)textOutBufferId
             options:(NSDictionary *)options
             resolve:(RCTPromiseResolveBlock)resolve
              reject:(RCTPromiseRejectBlock)reject {
  // Registered here, on the module queue, so a cancelOcrRecognize that follows always finds it.
  NSString *beginOperationId = options[@"operationId"];
  std::shared_ptr<sherpaonnx::cancel::ScopedCancel> cancelScope;
  if ([beginOperationId isKindOfClass:[NSString class]] && beginOperationId.length > 0) {
    cancelScope = std::make_shared<sherpaonnx::cancel::ScopedCancel>(
        std::string([beginOperationId UTF8String]), sherpaonnx::cancel::Early::kIgnore);
  }
  // The run is registered and the engine leased here, on the module queue, in call order: a destroy
  // that follows resolves at once (it stops the run, which ends cancelled) and a re-init waits for
  // the run or answers busy. The run itself is off the module queue: a page of a large document
  // takes seconds. The registration comes before the lease (common/OcrRunTracker.h).
  const std::string iid = OcrInstanceIdOf(instanceId);
  auto runScope = std::make_shared<OcrRunScope>(
      iid, sherpa_onnx::ocr::OcrRuns().Begin(
               iid, ([beginOperationId isKindOfClass:[NSString class]] ? std::string([beginOperationId UTF8String])
                                                                       : std::string())));
  sherpaonnx::SoRegistryStatus leaseStatus = sherpaonnx::SoRegistryStatus::kOk;
  auto engineLease = std::make_shared<OcrLease>(OcrEngines().acquire(iid, &leaseStatus));
  if (!*engineLease) {
    RejectOcr(reject, sherpaonnx::SoRegistryError(leaseStatus, "OCR", iid));
    return;
  }
  // A recognize that waits in the instance queue is ended at once when a destroy / re-init quiesce
  // or a cancel by operation id reaches it (it does not wait for the runs ahead of it): the hook
  // frees its lease and rejects OCR_CANCELLED, and the block then does nothing (TryStart). Template
  // v2.5: a cancelled run is not restored when the re-init answers busy.
  runScope->run->SetQueuedStop([engineLease, reject]() {
    *engineLease = OcrLease();
    reject(kOcrCancelled, @"OCR recognize was cancelled", nil);
  });
  SherpaOnnxRunInference(@"ocr", instanceId, ^{
  // The block owns the registrations (captured copies): they end with the run (common/SoCancel.h).
  if (!runScope->run->TryStart()) return;  // already ended by the queued-stop hook
  @try {
    try {
      auto *engine = engineLease->get();

      // The output buffer must exist and be empty (same checks as Android).
      std::string textId = textOutBufferId ? [textOutBufferId UTF8String] : "";
      auto textEntry = txt_get_offline_entry(textId);
      if (!textEntry) {
        reject(kOcrInvalidArg,
               [NSString stringWithFormat:@"Offline text buffer not found: %@",
                                          textOutBufferId],
               nil);
        return;
      }
      if (textEntry->populated) {
        reject(kOcrAlreadyPopulated,
               [NSString stringWithFormat:@"Text buffer already populated: %@",
                                          textOutBufferId],
               nil);
        return;
      }

      NSString *operationId = options[@"operationId"];
      NSString *granularity = options[@"granularity"] ?: @"line";
      std::string opId = operationId ? [operationId UTF8String] : "";
      std::string imageId = imageBufferId ? [imageBufferId UTF8String] : "";
      int progressMinIntervalMs = sherpa_onnx::ocr::kOcrProgressMinIntervalMs;
      id intervalObj = options[@"progressMinIntervalMs"];
      if ([intervalObj respondsToSelector:@selector(intValue)]) {
        int parsed = [intervalObj intValue];
        progressMinIntervalMs = parsed < 0 ? 0 : parsed;
      }

      OcrEngine::RecognizeOptions ropts;
      ropts.granularity = ParseGranularity(granularity);
      ropts.progress_min_interval_ms = progressMinIntervalMs;
      NSString *recognizeSpec = options[@"recognizeSpec"];
      if ([recognizeSpec isKindOfClass:[NSString class]] && recognizeSpec.length > 0) {
        ropts.recognize_spec = [recognizeSpec UTF8String];
      }
      NSString *readingDirection = options[@"readingDirection"];
      if ([readingDirection isKindOfClass:[NSString class]] &&
          [readingDirection isEqualToString:@"rtl"]) {
        ropts.reading_direction = sherpa_onnx::ocr::OcrReadingDirection::kRtl;
      }
      id framesObj = options[@"frames"];
      if ([framesObj isKindOfClass:[NSArray class]]) {
        for (id v in (NSArray *)framesObj) {
          ropts.frame_indices.push_back([v intValue]);
        }
      }
      {
        const auto run = runScope->run;
        ropts.cancel = [cancelScope, run]() {
          return (cancelScope != nullptr && cancelScope->IsCancelled()) || run->IsStopped();
        };
      }
      if (!opId.empty()) {
        __weak SherpaOnnx *weakSelf = self;
        ropts.progress = [weakSelf, operationId](
                             const sherpa_onnx::ocr::OcrProgressTick &tick) {
          EmitOcrProgress(weakSelf, operationId, tick.done, tick.total,
                          [NSString stringWithUTF8String:tick.phase.c_str()],
                          tick.frame_index, tick.frame_count);
        };
      }

      auto outcome = engine->RecognizeMulti(imageId, ropts);

      if (outcome.cancelled) {
        reject(kOcrCancelled,
               [NSString stringWithUTF8String:outcome.errorMessage.c_str()],
               nil);
        return;
      }
      if (!outcome.ok) {
        SherpaRejectRun(reject, kOcrRecognizeFailed, outcome.errorCode,
                        [NSString stringWithUTF8String:outcome.errorMessage.c_str()],
                        engine->ExecutionProvider());
        return;
      }

      // Shared with Android: text, spans with frame metadata, OCR layout.
      std::string populateCode;
      std::string populateError;
      if (!sherpa_onnx::ocr::PopulateTextFromOcr(textId, imageId, outcome.family,
                                                 outcome.result, &populateCode,
                                                 &populateError)) {
        reject(kOcrAlreadyPopulated,
               populateError.empty()
                   ? @"Text buffer already populated"
                   : [NSString stringWithUTF8String:populateError.c_str()],
               nil);
        return;
      }
      if (outcome.family.empty()) {
        reject(kOcrInternal, @"recognize result missing family", nil);
        return;
      }
      NSMutableDictionary *payload = [@{
        @"family" : [NSString stringWithUTF8String:outcome.family.c_str()] ?: @"",
        @"spanCount" : @(static_cast<NSInteger>(outcome.result.spans.size())),
        @"raw" : [NSString stringWithUTF8String:outcome.result.raw_utf8.c_str()]
            ?: @"",
        @"instructionSpec" :
            [NSString stringWithUTF8String:outcome.result.instruction_spec.c_str()]
            ?: @"",
      } mutableCopy];
      if (sherpa_onnx::ocr::IsOcrVlmFamily(outcome.family)) {
        payload[@"stopReason"] =
            [NSString stringWithUTF8String:outcome.result.stop_reason.c_str()] ?: @"";
        payload[@"complete"] = @(outcome.result.complete);
      }
      if (outcome.result.has_content) {
        NSMutableDictionary *content = [@{
          @"format" : [NSString stringWithUTF8String:sherpa_onnx::ocr::OcrContentFormatName(
                          outcome.result.content.format)]
              ?: @"markdown",
          @"value" : [NSString stringWithUTF8String:outcome.result.content.value.c_str()]
              ?: @"",
        } mutableCopy];
        if (!outcome.result.content.language.empty()) {
          content[@"language"] =
              [NSString stringWithUTF8String:outcome.result.content.language.c_str()] ?: @"";
        }
        payload[@"content"] = content;
      }
      NSMutableArray *elements = [NSMutableArray arrayWithCapacity:outcome.result.elements.size()];
      for (const auto &element : outcome.result.elements) {
        NSMutableDictionary *el = [@{
          @"kind" : [NSString stringWithUTF8String:sherpa_onnx::ocr::OcrElementKindName(
                        element.kind)]
              ?: @"text",
          @"frameIndex" : @(element.frame_index),
        } mutableCopy];
        if (element.has_quad) {
          NSMutableArray *quad = [NSMutableArray arrayWithCapacity:8];
          for (int i = 0; i < 8; ++i) {
            [quad addObject:@(element.quad.xy[i])];
          }
          el[@"quad"] = quad;
        }
        if (element.has_utf16) {
          el[@"utf16Start"] = @(element.utf16_start);
          el[@"utf16End"] = @(element.utf16_end);
        }
        if (element.heading_level) {
          el[@"headingLevel"] = @(*element.heading_level);
        }
        if (element.checked) {
          el[@"checked"] = @(*element.checked);
        }
        [elements addObject:el];
      }
      payload[@"elements"] = elements;
      resolve(payload);
    } catch (const std::exception &e) {
      reject(kOcrInternal, [NSString stringWithUTF8String:e.what()], nil);
    }
  } @catch (NSException *ex) {
    reject(kOcrInternal, ex.reason, nil);
  } @catch (...) {
    reject(kOcrInternal, @"unexpected native error", nil);
  }
  });
}

- (void)cancelOcrRecognize:(NSString *)operationId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject {
  const std::string op = operationId ? [operationId UTF8String] : "";
  sherpaonnx::cancel::Cancel(op);
  // A recognize still queued behind other runs of its instance rejects now, not when it reaches the head.
  sherpa_onnx::ocr::OcrRuns().StopOperation(op);
  resolve(nil);
}

- (void)destroyOcr:(NSString *)instanceId
          resolve:(RCTPromiseResolveBlock)resolve
           reject:(RCTPromiseRejectBlock)reject {
    SherpaOnnxRunModelLifecycle(@"ocr", ^{
  // Deferred-free: the id is gone at once (a new use is OCR_INSTANCE_NOT_FOUND), its recognize runs
  // are stopped, and the engine is released when its last running use ends. Never waits, never
  // busy; an unknown id resolves, a blank id is OCR_INVALID_ARGUMENT.
  const std::string iid = OcrInstanceIdOf(instanceId);
  const sherpaonnx::SoRegistryStatus status =
      OcrEngines().remove(iid, [&] { sherpa_onnx::ocr::OcrRuns().StopAll(iid); });
  if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
    RejectOcr(reject, sherpaonnx::SoRegistryError(status, "OCR", iid));
    return;
  }
  resolve(nil);
    });
}

@end
