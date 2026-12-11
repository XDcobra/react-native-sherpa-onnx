#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import "../../lifecycle/SherpaOnnxModelLifecycleQueue.h"
#include "AudioRegistry.h"
#include "CodedSplit.h"
#include "OfflineAudioViewError.h"
#include "SoReject.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include "../core/AlignmentBridgeUtils.h"
#include "../../../android/src/main/cpp/alignment/sherpa_onnx_alignment_engine.hpp"
#include "../../../android/src/main/cpp/alignment/sherpa_onnx_ctc_alignment.hpp"
#include "../../../android/src/main/cpp/jni/model_detect/common/sherpa-onnx-model-detect.h"
#include "../../detect/native/sherpa-onnx-public-language-row-bridge.h"

#include <atomic>
#include <unordered_set>
#import <objc/runtime.h>
#include <memory>
#include <mutex>
#include <new>
#include <cctype>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

// What one module instance owns: the engines it registered, and whether it was invalidated. The
// flag and the registration share one lock, so an init cannot register its engine after the
// invalidation freed the others (nothing in the new JS context knows its id, the model would
// stay until the process ends). The registry is process wide; this state is per module instance,
// so invalidating one module never touches the engines of another that is alive.
@interface SherpaAlignmentModuleState : NSObject {
 @public
  std::mutex mutex;
  bool invalidated;
  std::unordered_set<std::string> ids;
}
@end

@implementation SherpaAlignmentModuleState
- (instancetype)init {
  self = [super init];
  if (self) {
    invalidated = false;
  }
  return self;
}
@end

static SherpaAlignmentModuleState *SherpaAlignmentStateOf(SherpaOnnx *module) {
  static char key;
  @synchronized(module) {
    SherpaAlignmentModuleState *state = objc_getAssociatedObject(module, &key);
    if (state == nil) {
      state = [[SherpaAlignmentModuleState alloc] init];
      objc_setAssociatedObject(module, &key, state, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    return state;
  }
}

namespace {

static NSString *alignmentKindToNSString(sherpaonnx::AlignmentModelKind kind) {
  using K = sherpaonnx::AlignmentModelKind;
  switch (kind) {
    case K::kWav2Vec2:
      return @"wav2vec2";
    default:
      return @"unknown";
  }
}

static NSDictionary *alignmentDetectResultToDict(
    const sherpaonnx::AlignmentDetectResult &result) {
  NSMutableArray *detectedModelsArray = [NSMutableArray array];
  for (const auto &model : result.detectedModels) {
    [detectedModelsArray addObject:@{
      @"type": [NSString stringWithUTF8String:model.type.c_str()] ?: @"",
      @"modelDir": [NSString stringWithUTF8String:model.modelDir.c_str()] ?: @""
    }];
  }

  NSMutableDictionary *dict = [@{
    @"success": @(result.ok),
    @"detectedModels": detectedModelsArray,
    @"modelType": alignmentKindToNSString(result.selectedKind),
  } mutableCopy];
  if (!result.paths.model.empty() || !result.paths.vocab.empty()) {
    NSMutableDictionary *paths = [NSMutableDictionary dictionary];
    if (!result.paths.model.empty()) {
      paths[@"model"] = [NSString stringWithUTF8String:result.paths.model.c_str()] ?: @"";
    }
    if (!result.paths.vocab.empty()) {
      paths[@"vocab"] = [NSString stringWithUTF8String:result.paths.vocab.c_str()] ?: @"";
    }
    dict[@"paths"] = paths;
  }
  if (!result.ok && !result.error.empty()) {
    dict[@"error"] = [NSString stringWithUTF8String:result.error.c_str()] ?: @"Alignment model detection failed";
  }

  if (!result.detectionSources.empty()) {
    NSMutableArray *sources = [NSMutableArray arrayWithCapacity:result.detectionSources.size()];
    for (auto s : result.detectionSources) {
      [sources addObject:[NSString stringWithUTF8String:sherpaonnx::DetectionSourceToLiteral(s)]];
    }
    dict[@"detectionSources"] = sources;
  }

  if (!result.derivedLanguages.empty()) {
    dict[@"languages"] =
        sherpaonnx::detect::bridge::PublicLanguageRowsToNSArray(result.derivedLanguages);
  }

  if (!result.quantization.empty()) {
    dict[@"quantization"] = [NSString stringWithUTF8String:result.quantization.c_str()] ?: @"";
  }

  return dict;
}

static NSString *const kAlignmentErrCode = @"ALIGNMENT_FAILED";
static NSString *const kAlignmentErrTextBufferNotFound = @"ALIGNMENT_TEXT_BUFFER_NOT_FOUND";
static NSString *const kAlignmentErrTextBufferKindMismatch = @"ALIGNMENT_TEXT_BUFFER_KIND_MISMATCH";
static NSString *const kAlignmentErrTextBufferEmpty = @"ALIGNMENT_TEXT_BUFFER_EMPTY";
static NSString *const kAlignmentErrAudioBufferNotFound = @"ALIGNMENT_AUDIO_BUFFER_NOT_FOUND";
static NSString *const kAlignmentErrAudioBufferKindMismatch = @"ALIGNMENT_AUDIO_BUFFER_KIND_MISMATCH";
static NSString *const kAlignmentErrAudioBufferEmpty = @"ALIGNMENT_AUDIO_BUFFER_EMPTY";
static NSString *const kAlignmentErrInitFailed = @"ALIGNMENT_INIT_FAILED";
static NSString *const kAlignmentErrOptionsInvalid = @"ALIGNMENT_OPTIONS_INVALID";
static NSString *const kAlignmentErrInvalidArgument = @"ALIGNMENT_INVALID_ARGUMENT";
static NSString *const kAlignmentErrDestroyed = @"ALIGNMENT_DESTROYED";
static NSString *const kAlignmentErrModelMissing = @"ALIGNMENT_MODEL_MISSING";
static NSString *const kAlignmentErrNativeAccurateFailed = @"ALIGNMENT_NATIVE_ACCURATE_FAILED";
static NSString *const kAlignmentErrForcedCtcFailed = @"ALIGNMENT_FORCED_CTC_FAILED";
static NSString *const kAlignmentErrAnchorOutOfRange = @"ALIGNMENT_ANCHOR_OUT_OF_RANGE";
static NSString *const kAlignmentErrNativeUnknown = @"ALIGNMENT_NATIVE_UNKNOWN";
static NSString *const kAlignmentErrOfflineOom = @"ALIGNMENT_OUT_OF_MEMORY";
static NSString *const kAlignmentOfflineOomMessage =
    @"Not enough memory for offline alignment. Please use smaller chunks or a streaming-friendly pipeline. "
    @"See docs/segmentation-engine.md for the segmentation engine.";
static NSString *const kSegmentErrBufferNotFound = @"SEGMENT_BUFFER_NOT_FOUND";
static NSString *const kSegmentErrBufferKindMismatch = @"SEGMENT_BUFFER_KIND_MISMATCH";
static NSString *const kSegmentErrInvalidArgument = @"SEGMENT_INVALID_ARGUMENT";
static NSString *const kSegmentErrInvalidState = @"SEGMENT_INVALID_STATE";
// The code of an engine failure text ("ALIGNMENT_<WHAT>: message", the shared parser), else
// ALIGNMENT_FAILED.
static NSString *extractAlignmentCodeFromMessage(NSString *message) {
  if (message == nil) return kAlignmentErrCode;
  std::string code;
  std::string rest;
  if (!so_coded_split(std::string([message UTF8String] ?: ""), {"ALIGNMENT_"}, &code, &rest)) {
    return kAlignmentErrCode;
  }
  return [NSString stringWithUTF8String:code.c_str()] ?: kAlignmentErrCode;
}

// The engine's session for a call that starts to run: false (the call is rejected) when the engine
// has been destroyed, or, with `requireModel`, was created without a model. `session` stays null
// for an engine without a model when the call needs none.
static bool AcquireAlignmentSession(
    NSString *instanceId, bool requireModel,
    std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> *session,
    RCTPromiseRejectBlock reject) {
  if (!sherpa_onnx::ctc_alignment::CtcAlignmentSessionRegistry::Instance().Lookup(
          instanceId != nil ? std::string([instanceId UTF8String]) : std::string(), session)) {
    reject(kAlignmentErrDestroyed,
           [NSString stringWithFormat:@"%@: the alignment engine has been destroyed: %@",
                                      kAlignmentErrDestroyed, instanceId],
           nil);
    return false;
  }
  if (requireModel && !*session) {
    reject(kAlignmentErrModelMissing,
           @"ALIGNMENT_MODEL_MISSING: this alignment engine was created without a model.",
           nil);
    return false;
  }
  return true;
}

static std::string alignmentTimingModeToSegmentTimingMode(const std::string &timingMode, const std::string &fallbackMode) {
  if (timingMode == "aligned") return "accurate";
  if (timingMode == "proportional" || timingMode == "estimated" || timingMode == "accurate" || timingMode == "vad") {
    return timingMode;
  }
  return fallbackMode;
}

static std::vector<std::string> splitTextUnits(const std::string &text, const std::string &granularity) {
  std::vector<std::string> units;
  if (granularity == "word") {
    std::string current;
    for (char c : text) {
      if (std::isspace(static_cast<unsigned char>(c))) {
        if (!current.empty()) {
          units.push_back(current);
          current.clear();
        }
      } else {
        current.push_back(c);
      }
    }
    if (!current.empty()) units.push_back(current);
    return units;
  }

  std::string current;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    current.push_back(c);
    if (c == '.' || c == '!' || c == '?') {
      size_t j = i + 1;
      while (j < text.size() && std::isspace(static_cast<unsigned char>(text[j]))) j++;
      if (!current.empty()) {
        units.push_back(current);
        current.clear();
      }
      i = j - 1;
    }
  }
  if (!current.empty()) units.push_back(current);
  return units;
}

static double unitWeight(const std::string &unit) {
  size_t count = 0;
  for (char c : unit) {
    if (!std::isspace(static_cast<unsigned char>(c))) count++;
  }
  return static_cast<double>(std::max<size_t>(1, count));
}

static std::vector<std::vector<std::string>> mapUnitsToAnchorsMonotonicWeight(
    const std::vector<std::string> &units,
    const std::vector<SegRecord> &anchors) {
  std::vector<std::vector<std::string>> out(anchors.size());
  if (units.empty() || anchors.empty()) return out;

  std::vector<double> anchorCum(anchors.size(), 0.0);
  double totalAnchor = 0.0;
  for (const auto &a : anchors) {
    totalAnchor += std::max(1, a.endSample - a.startSample);
  }
  totalAnchor = std::max(1.0, totalAnchor);
  double accAnchor = 0.0;
  for (size_t i = 0; i < anchors.size(); ++i) {
    accAnchor += std::max(1, anchors[i].endSample - anchors[i].startSample);
    anchorCum[i] = accAnchor / totalAnchor;
  }

  std::vector<double> weights(units.size(), 1.0);
  double totalWeight = 0.0;
  for (size_t i = 0; i < units.size(); ++i) {
    weights[i] = unitWeight(units[i]);
    totalWeight += weights[i];
  }
  totalWeight = std::max(1.0, totalWeight);
  double accUnits = 0.0;
  for (size_t i = 0; i < units.size(); ++i) {
    const double mid = (accUnits + (weights[i] / 2.0)) / totalWeight;
    size_t anchorIdx = 0;
    while (anchorIdx + 1 < anchorCum.size() && anchorCum[anchorIdx] < mid) {
      anchorIdx++;
    }
    out[anchorIdx].push_back(units[i]);
    accUnits += weights[i];
  }
  return out;
}

static sherpaonnx::alignment::bridge::PcmSliceDescriptor pcmSliceFromCodegen(
    NSString *audioBufferId,
    double startSample,
    double sampleCount) {
  sherpaonnx::alignment::bridge::PcmSliceDescriptor descriptor;
  descriptor.audioBufferId =
      (audioBufferId != nil) ? std::string([audioBufferId UTF8String]) : std::string();
  descriptor.startSample = static_cast<int32_t>(startSample);
  descriptor.sampleCount = static_cast<int32_t>(sampleCount);
  return descriptor;
}

}  // namespace

@implementation SherpaOnnx (Alignment)

- (void)detectAlignmentModel:(NSString *)modelDir
                   modelType:(NSString *)modelType
                quantization:(NSString *)quantization
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  SherpaOnnxRunDetect( ^{
  @try {
    std::string modelDirStr = (modelDir != nil) ? [modelDir UTF8String] : "";
    std::string modelTypeStr =
        (modelType != nil && [modelType length] > 0) ? [modelType UTF8String]
                                                      : "auto";
    std::string quantStr =
        (quantization != nil && [quantization length] > 0) ? [quantization UTF8String] : "";
    auto result = sherpaonnx::DetectAlignmentModel(modelDirStr, modelTypeStr, quantStr);
    resolve(alignmentDetectResultToDict(result));
  } @catch (NSException *exception) {
    reject(@"ALIGNMENT_DETECT_FAILED",
           [NSString stringWithFormat:@"Alignment detect failed: %@",
                                      exception.reason],
           nil);
  } @catch (...) {
    reject(@"ALIGNMENT_DETECT_FAILED",
           [NSString stringWithFormat:@"Alignment detect failed: %@",
                                      @"unexpected native error"],
           nil);
  }
  });
}

- (void)initializeAlignment:(NSString *)instanceId
                    options:(NSDictionary *)options
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  // Taken here, before the init is queued: an init that waits behind other alignment work while
  // the module is invalidated must see the invalidation, not the state of a later moment.
  SherpaAlignmentModuleState *state = SherpaAlignmentStateOf(self);
  SherpaOnnxRunModelLifecycle(@"alignment", ^{
    // The attempt report of this engine's model creation, success or failure.
    sherpa_onnx::ctc_alignment::ProviderInfo providerInfo;
    try {
      const std::string id = instanceId != nil ? std::string([instanceId UTF8String]) : std::string();
      if (id.empty() ||
          sherpa_onnx::ctc_alignment::CtcAlignmentSessionRegistry::Instance().Lookup(id, nullptr)) {
        reject(kAlignmentErrInvalidArgument,
               [NSString stringWithFormat:@"instanceId must be new and not empty: %@", instanceId],
               nil);
        return;
      }
      const std::string modelPath = sherpaonnx::alignment::bridge::ParseAlignmentModelPath(options);
      const std::string vocabPath = sherpaonnx::alignment::bridge::ParseAlignmentVocabPath(options);
      const std::string provider = sherpaonnx::alignment::bridge::ParseAlignmentProvider(options);
      const int32_t numThreads = sherpaonnx::alignment::bridge::ParseAlignmentNumThreads(options);
      const auto invalidatedError = [] {
        return std::runtime_error(
            "ALIGNMENT_INIT_FAILED: the module was invalidated while the engine was created.");
      };
      {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->invalidated) throw invalidatedError();  // no model is built for a gone context
      }
      std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> session;
      if (!modelPath.empty()) {
        session = sherpa_onnx::alignment::CreateAlignmentSession(
            modelPath, vocabPath, provider, numThreads, &providerInfo);
      }
      const bool hasModel = session != nullptr;
      {
        // The check and the registration are one step with respect to the invalidation.
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->invalidated) throw invalidatedError();  // `session` is freed on the way out
        sherpa_onnx::ctc_alignment::CtcAlignmentSessionRegistry::Instance().Add(id, std::move(session));
        state->ids.insert(id);
      }
      NSMutableDictionary *out = [@{
        @"instanceId": instanceId ?: @"",
        @"hasModel": @(hasModel),
      } mutableCopy];
      if (hasModel) {
        out[@"executionProvider"] = SherpaExecutionProviderString(providerInfo.execution_provider);
        out[@"providerAttempts"] = SherpaProviderAttempts(providerInfo.report);
      }
      resolve(out);
    } catch (const std::bad_alloc &) {
      SherpaRejectOutOfMemory(reject, kAlignmentErrOfflineOom, kAlignmentOfflineOomMessage,
                              providerInfo.report);
    } catch (const std::exception &e) {
      NSString *message = [NSString stringWithUTF8String:e.what()] ?: @"Alignment engine init failed";
      if (sherpaonnx::IsOutOfMemory(e)) {
        SherpaRejectOutOfMemory(reject, kAlignmentErrOfflineOom, message, providerInfo.report);
      } else if ([message hasPrefix:kAlignmentErrOptionsInvalid]) {
        // A rejected option is not an init attempt: no attempts, no provider.
        SherpaRejectInit(reject, kAlignmentErrOptionsInvalid, message, std::string());
      } else {
        SherpaRejectInit(reject, kAlignmentErrInitFailed, message, providerInfo.report);
      }
    } catch (...) {
      SherpaRejectInit(reject, kAlignmentErrInitFailed, @"Alignment engine init failed",
                       providerInfo.report);
    }
  });
}

// Frees the engine's model at once: the registry drops its reference, a call that runs keeps the
// session alive until it returns, a call that has not started finds no engine and rejects with
// ALIGNMENT_DESTROYED. The JS engine waits for its own calls before it calls this.
- (void)destroyAlignment:(NSString *)instanceId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
  SherpaAlignmentModuleState *state = SherpaAlignmentStateOf(self);
  SherpaOnnxRunModelLifecycle(@"alignment", ^{
    const std::string id = instanceId != nil ? std::string([instanceId UTF8String]) : std::string();
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      state->ids.erase(id);
    }
    sherpa_onnx::ctc_alignment::CtcAlignmentSessionRegistry::Instance().Remove(id);
    resolve(nil);
  });
}

- (void)alignOfflineTextToAudio:(NSString *)instanceId
                  textInBufferId:(NSString *)textInBufferId
                 audioInBufferId:(NSString *)audioInBufferId
               segmentOutBufferId:(NSString *)segmentOutBufferId
                            mode:(NSString *)mode
                     granularity:(NSString *)granularity
                         options:(NSDictionary *)options
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  if (textInBufferId == nil || [textInBufferId length] == 0) {
    reject(kAlignmentErrTextBufferNotFound, @"textInBufferId is required", nil);
    return;
  }
  if (audioInBufferId == nil || [audioInBufferId length] == 0) {
    reject(kAlignmentErrAudioBufferNotFound, @"audioInBufferId is required", nil);
    return;
  }
  if (segmentOutBufferId == nil || [segmentOutBufferId length] == 0) {
    reject(kSegmentErrInvalidArgument, @"segmentOutBufferId is required", nil);
    return;
  }

  // The engine is looked up when the call starts to run, on the engine's queue: a destroy that
  // lands before that rejects the call, one that lands later cannot free the session under it
  // (the call holds its own reference).
  SherpaOnnxRunInference(@"alignment", instanceId, ^{
    std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> session;
    if (!AcquireAlignmentSession(instanceId, /*requireModel=*/false, &session, reject)) return;
    try {
      std::string textId = [textInBufferId UTF8String];
      std::string audioId = [audioInBufferId UTF8String];
      std::string segmentOutId = [segmentOutBufferId UTF8String];

      if (textId.find("txt_off_") != 0) {
        reject(kAlignmentErrTextBufferKindMismatch,
               [NSString stringWithFormat:@"Expected offline text buffer (txt_off_*), got: %@", textInBufferId],
               nil);
        return;
      }

      {
        std::lock_guard<std::mutex> txtLock(g_txt_mutex);
        auto it = g_txt_offline.find(textId);
        if (it == g_txt_offline.end()) {
          if (g_txt_live.find(textId) != g_txt_live.end()) {
            reject(kAlignmentErrTextBufferKindMismatch,
                   [NSString stringWithFormat:@"Expected offline text buffer (txt_off_*), got live buffer: %@", textInBufferId],
                   nil);
          } else {
            reject(kAlignmentErrTextBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", textInBufferId],
                   nil);
          }
          return;
        }
      }

      std::string inputText;
      {
        TxtOfflineTextView textView;
        std::string viewCode;
        std::string viewMsg;
        if (!txt_acquire_offline_text_view(textId, /*allowEmpty=*/false, &textView, &viewCode, &viewMsg) &&
            viewCode == "TEXT_BUFFER_NOT_FOUND") {
          reject(kAlignmentErrTextBufferNotFound,
                 [NSString stringWithFormat:@"Offline text buffer not found: %@", textInBufferId],
                 nil);
          return;
        }
        if (textView.bytes == 0 || textView.data == nullptr) {
          reject(kAlignmentErrTextBufferEmpty,
                 [NSString stringWithFormat:@"Offline text buffer is empty or not populated: %@", textInBufferId],
                 nil);
          return;
        }
        inputText.assign(textView.data, textView.bytes);
      }

      if (audioId.find("off_") != 0) {
        reject(kAlignmentErrAudioBufferKindMismatch,
               [NSString stringWithFormat:@"Expected offline audio buffer (off_*), got: %@", audioInBufferId],
               nil);
        return;
      }

      {
        std::lock_guard<std::mutex> paLock(g_pa_mutex);
        auto it = g_pa_offline.find(audioId);
        if (it == g_pa_offline.end()) {
          if (g_pa_live.find(audioId) != g_pa_live.end()) {
            reject(kAlignmentErrAudioBufferKindMismatch,
                   [NSString stringWithFormat:@"Expected offline audio buffer (off_*), got live buffer: %@", audioInBufferId],
                   nil);
          } else {
            reject(kAlignmentErrAudioBufferNotFound,
                   [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioInBufferId],
                   nil);
          }
          return;
        }
      }
      if (segmentOutId.find("seg_off_") != 0) {
        reject(kSegmentErrBufferKindMismatch,
               [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*), got: %@", segmentOutBufferId],
               nil);
        return;
      }
      std::shared_ptr<SegOfflineEntry> outputEntry;
      {
        std::lock_guard<std::mutex> segLock(g_seg_mutex);
        auto segIt = g_seg_offline.find(segmentOutId);
        if (segIt == g_seg_offline.end()) {
          reject(kSegmentErrBufferNotFound,
                 [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentOutBufferId],
                 nil);
          return;
        }
        outputEntry = segIt->second;
      }

      int inputSampleRate = 0;
      int inputNumSamples = 0;
      std::string paMetaErrCode;
      std::string paMetaErrMsg;
      if (!pa_get_offline_metadata(audioId, &inputSampleRate, &inputNumSamples, &paMetaErrCode, &paMetaErrMsg)) {
        reject(kAlignmentErrAudioBufferNotFound,
               [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioInBufferId],
               nil);
        return;
      }

      if (inputSampleRate <= 0 || inputNumSamples <= 0) {
        reject(kAlignmentErrAudioBufferEmpty,
               [NSString stringWithFormat:@"Offline audio buffer is empty: %@", audioInBufferId],
               nil);
        return;
      }

      std::string modeStr = sherpaonnx::alignment::bridge::NormalizeMode(mode);
      std::string granularityStr = sherpaonnx::alignment::bridge::NormalizeGranularity(granularity);
      if (modeStr == "vad" && granularityStr == "character") {
        reject(kSegmentErrInvalidArgument, @"mode=vad supports only sentence or word granularity", nil);
        return;
      }
      sherpa_onnx::alignment::AlignmentResult result;
      if (modeStr == "proportional") {
        result = sherpa_onnx::alignment::AlignProportional(
            inputText,
            inputNumSamples,
            inputSampleRate,
            granularityStr);
      } else if (modeStr == "estimated") {
        int32_t sr = sherpaonnx::alignment::bridge::ParseEstimatedSampleRate(options, inputSampleRate);
        auto counts = sherpaonnx::alignment::bridge::ParseSegmentSampleCounts(options);
        result = sherpa_onnx::alignment::AlignEstimated(
            inputText,
            counts,
            sr,
            granularityStr);
      } else if (modeStr == "accurate") {
        if (!session) {
          reject(kAlignmentErrModelMissing,
                 @"ALIGNMENT_MODEL_MISSING: this alignment engine was created without a model.",
                 nil);
          return;
        }
        PaOfflineSampleView pcmView;
        std::string pcmErrCode;
        std::string pcmErrMsg;
        if (!pa_acquire_offline_sample_view(audioId, -1, -1, &pcmView, &pcmErrCode, &pcmErrMsg)) {
          // Missing: ALIGNMENT_AUDIO_BUFFER_NOT_FOUND; a file changed in place keeps its audio code.
          SoRejectIfFailed(so_offline_audio_view_error("ALIGNMENT_AUDIO_BUFFER_NOT_FOUND", audioId,
                                                       pcmErrCode, pcmErrMsg),
                           reject);
          return;
        }
        if (pcmView.count == 0 || pcmView.data == nullptr) {
          reject(kAlignmentErrAudioBufferEmpty,
                 [NSString stringWithFormat:@"Offline audio buffer is empty: %@", audioInBufferId],
                 nil);
          return;
        }
        result = sherpa_onnx::alignment::AlignAccurateFromPcm(
            *session,
            inputText,
            pcmView.data,
            pcmView.count,
            pcmView.sampleRate,
            granularityStr);
      } else if (modeStr == "vad") {
        const std::string segSourceId = sherpaonnx::alignment::bridge::ParseSegmentationBufferId(options);
        if (segSourceId.find("seg_off_") != 0) {
          reject(kSegmentErrBufferKindMismatch,
                 [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*), got: %s", segSourceId.c_str()],
                 nil);
          return;
        }
        std::vector<SegRecord> anchors;
        {
          std::lock_guard<std::mutex> segLock(g_seg_mutex);
          auto it = g_seg_offline.find(segSourceId);
          if (it == g_seg_offline.end()) {
            reject(kSegmentErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline segment buffer not found: %s", segSourceId.c_str()],
                   nil);
            return;
          }
          for (const auto &segment : it->second->segments) {
            if (segment.kind == "speech" && segment.endSample >= segment.startSample) {
              anchors.push_back(segment);
            }
          }
        }
        if (anchors.empty()) {
          std::lock_guard<std::mutex> segLock(g_seg_mutex);
          if (outputEntry->segments.size() > 0) {
            reject(kSegmentErrInvalidState,
                   [NSString stringWithFormat:@"Offline segment buffer already populated: %@", segmentOutBufferId],
                   nil);
            return;
          }
          outputEntry->segments.clear();
          resolve(@{
            @"outputSegmentBufferId": segmentOutBufferId,
            @"segmentsWritten": @(0),
          });
          return;
        }

        const auto units = splitTextUnits(inputText, granularityStr);
        const auto mapped = mapUnitsToAnchorsMonotonicWeight(units, anchors);
        std::vector<SegRecord> records;
        records.reserve(anchors.size());
        const size_t unmappedCount = std::count_if(mapped.begin(), mapped.end(), [](const auto &group) {
          return group.empty();
        });
        for (size_t i = 0; i < anchors.size(); ++i) {
          const auto &group = mapped[i];
          if (group.empty()) continue;
          std::string textJoined;
          for (size_t j = 0; j < group.size(); ++j) {
            if (j > 0) textJoined += " ";
            textJoined += group[j];
          }
          if (textJoined.empty()) continue;
          const auto &anchor = anchors[i];
          SegRecord r;
          r.id = "seg_align_vad_" + std::to_string(i) + "_" + std::to_string(anchor.startSample) + "_" + std::to_string(anchor.endSample);
          r.kind = "alignment";
          r.sourceAudioBufferId = audioId;
          r.startSample = anchor.startSample;
          r.endSample = anchor.endSample;
          r.sampleRate = inputSampleRate;
          r.durationUs = seg_frames_to_us(std::max(0, anchor.endSample - anchor.startSample), inputSampleRate);
          NSDictionary *tokenMetadata = @{
            @"mappingStrategy": @"vadMonotonicWeightDP",
            @"textUnitCount": @(units.size()),
            @"vadAnchorCount": @(anchors.size()),
            @"mappedUnitCount": @(group.size()),
            @"unmappedVadAnchorCount": @(unmappedCount),
          };
          NSDictionary *payload = @{
            @"text": [NSString stringWithUTF8String:textJoined.c_str()] ?: @"",
            @"timingMode": @"vad",
            @"granularity": [NSString stringWithUTF8String:granularityStr.c_str()] ?: @"sentence",
            @"tokenMetadata": tokenMetadata,
          };
          NSData *payloadData = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
          if (payloadData != nil) {
            r.payloadJson.assign((const char *)payloadData.bytes, payloadData.length);
          }
          records.push_back(std::move(r));
        }
        {
          std::lock_guard<std::mutex> segLock(g_seg_mutex);
          if (outputEntry->segments.size() > 0) {
            reject(kSegmentErrInvalidState,
                   [NSString stringWithFormat:@"Offline segment buffer already populated: %@", segmentOutBufferId],
                   nil);
            return;
          }
          outputEntry->segments = records;
        }
        resolve(@{
          @"outputSegmentBufferId": segmentOutBufferId,
          @"segmentsWritten": @((int)records.size()),
        });
        return;
      } else {
        throw std::runtime_error("Unsupported alignment mode");
      }
      const std::string timingMode = alignmentTimingModeToSegmentTimingMode(result.timing_mode, modeStr);
      std::vector<SegRecord> records;
      records.reserve(result.subtitles.size());
      for (int i = 0; i < (int)result.subtitles.size(); ++i) {
        const auto &item = result.subtitles[i];
        const int startSample = std::max(0, static_cast<int>(std::round(item.start_s * inputSampleRate)));
        const int endSample = std::max(startSample, static_cast<int>(std::round(item.end_s * inputSampleRate)));
        SegRecord r;
        r.id = "seg_align_" + std::to_string(i) + "_" + std::to_string(startSample) + "_" + std::to_string(endSample);
        r.kind = "alignment";
        r.sourceAudioBufferId = audioId;
        r.startSample = startSample;
        r.endSample = endSample;
        r.sampleRate = inputSampleRate;
        r.durationUs = seg_frames_to_us(std::max(0, endSample - startSample), inputSampleRate);
        NSDictionary *payload = @{
          @"text": [NSString stringWithUTF8String:item.text.c_str()] ?: @"",
          @"timingMode": [NSString stringWithUTF8String:timingMode.c_str()] ?: @"",
          @"granularity": [NSString stringWithUTF8String:granularityStr.c_str()] ?: @"sentence",
        };
        NSData *payloadData = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
        if (payloadData != nil) {
          r.payloadJson.assign((const char *)payloadData.bytes, payloadData.length);
        }
        records.push_back(std::move(r));
      }
      {
        std::lock_guard<std::mutex> segLock(g_seg_mutex);
        if (outputEntry->segments.size() > 0) {
          reject(kSegmentErrInvalidState,
                 [NSString stringWithFormat:@"Offline segment buffer already populated: %@", segmentOutBufferId],
                 nil);
          return;
        }
        outputEntry->segments = records;
      }
      resolve(@{
        @"outputSegmentBufferId": segmentOutBufferId,
        @"segmentsWritten": @((int)records.size()),
      });
    } catch (const std::bad_alloc &) {
      reject(kAlignmentErrOfflineOom, kAlignmentOfflineOomMessage, nil);
    } catch (const std::exception &e) {
      NSString *errorMsg = [NSString stringWithUTF8String:e.what()] ?: @"Alignment failed";
      SherpaRejectRun(reject, kAlignmentErrCode,
                      std::string([extractAlignmentCodeFromMessage(errorMsg) UTF8String]), errorMsg,
                      session ? session->ExecutionProvider() : std::string());
    } catch (...) {
      reject(kAlignmentErrCode, @"Alignment failed", nil);
    }
  });
}

- (void)alignAccurateFromPcm:(NSString *)instanceId
                         text:(NSString *)text
                          pcm:(JS::NativeSherpaOnnx::SpecAlignAccurateFromPcmPcm &)pcm
                   sampleRate:(double)sampleRate
                  granularity:(NSString *)granularity
                     language:(NSString *)language
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  // The codegen struct is only valid for the duration of this call; copy
  // everything needed before the async block.
  const auto descriptor = pcmSliceFromCodegen(
      pcm.audioBufferId(),
      pcm.startSample(),
      pcm.sampleCount());
  SherpaOnnxRunInference(@"alignment", instanceId, ^{
    std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> session;
    if (!AcquireAlignmentSession(instanceId, /*requireModel=*/true, &session, reject)) return;
    try {
      const std::string textStr =
          (text != nil) ? std::string([text UTF8String]) : std::string();
      const std::string granularityStr =
          sherpaonnx::alignment::bridge::NormalizeGranularity(granularity);
      const std::string languageStr =
          (language != nil) ? std::string([language UTF8String]) : std::string();
        (void)languageStr;

      if (textStr.empty()) {
        reject(kAlignmentErrNativeAccurateFailed,
               @"ALIGNMENT_NATIVE_ACCURATE_FAILED: text must not be empty.",
               nil);
        return;
      }
      if (!std::isfinite(sampleRate) || sampleRate <= 0.0) {
        reject(kAlignmentErrNativeAccurateFailed,
               @"ALIGNMENT_NATIVE_ACCURATE_FAILED: sampleRate must be positive.",
               nil);
        return;
      }

      if (descriptor.audioBufferId.rfind("off_", 0) != 0) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm.audioBufferId must reference an offline audio buffer.",
               nil);
        return;
      }

      int bufferSampleRate = 0;
      int bufferNumSamples = 0;
      std::string metaErrCode;
      std::string metaErrMsg;
      if (!pa_get_offline_metadata(
              descriptor.audioBufferId,
              &bufferSampleRate,
              &bufferNumSamples,
              &metaErrCode,
              &metaErrMsg)) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm.audioBufferId was not found.",
               nil);
        return;
      }

      const int requestedSampleRate = static_cast<int>(sampleRate);
      if (bufferSampleRate != requestedSampleRate) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: sampleRate mismatch for pcm slice.",
               nil);
        return;
      }

      const int64_t endExclusive =
          static_cast<int64_t>(descriptor.startSample) +
          static_cast<int64_t>(descriptor.sampleCount);
      if (descriptor.startSample < 0 || descriptor.sampleCount <= 0 ||
          endExclusive > static_cast<int64_t>(bufferNumSamples)) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm slice must be within offline buffer bounds.",
               nil);
        return;
      }

      PaOfflineSampleView pcmView;
      std::string sliceErrCode;
      std::string sliceErrMsg;
      const int sliceEnd = descriptor.startSample + descriptor.sampleCount;
      if (!pa_acquire_offline_sample_view(
              descriptor.audioBufferId, descriptor.startSample, sliceEnd, &pcmView, &sliceErrCode,
              &sliceErrMsg)) {
        // Missing: ALIGNMENT_AUDIO_BUFFER_NOT_FOUND; a file changed in place keeps its audio code.
        SoRejectIfFailed(so_offline_audio_view_error("ALIGNMENT_AUDIO_BUFFER_NOT_FOUND",
                                                     descriptor.audioBufferId, sliceErrCode,
                                                     sliceErrMsg),
                         reject);
        return;
      }
      if (pcmView.count == 0 || pcmView.data == nullptr) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: failed to resolve pcm slice from offline buffer.",
               nil);
        return;
      }

      sherpa_onnx::alignment::AlignmentResult result;
      try {
        result = sherpa_onnx::alignment::AlignAccurateFromPcm(
            *session,
            textStr,
            pcmView.data,
            pcmView.count,
            requestedSampleRate,
            granularityStr);
      } catch (const std::bad_alloc &) {
        throw;  // keep the out-of-memory mapping of the outer catch
      } catch (const std::exception &e) {
        // A run that failed off cpu keeps ALIGNMENT_PROVIDER_FAILED.
        if (sherpaonnx::IsProviderFailureMessage(e.what())) throw;
        throw std::runtime_error(
            std::string("ALIGNMENT_NATIVE_ACCURATE_FAILED: ") + e.what());
      }

      NSMutableArray *subtitles =
          [NSMutableArray arrayWithCapacity:result.subtitles.size()];
      for (const auto &item : result.subtitles) {
        [subtitles addObject:@{
          @"text": [NSString stringWithUTF8String:item.text.c_str()] ?: @"",
          @"start": @(item.start_s),
          @"end": @(item.end_s),
        }];
      }

      const std::string normalizedTimingMode =
          alignmentTimingModeToSegmentTimingMode(result.timing_mode, "accurate");
      resolve(@{
        @"subtitles": subtitles,
        @"timingMode": [NSString stringWithUTF8String:normalizedTimingMode.c_str()] ?: @"accurate",
      });
    } catch (const std::bad_alloc &) {
      reject(kAlignmentErrOfflineOom, kAlignmentOfflineOomMessage, nil);
    } catch (const std::exception &e) {
      NSString *errorMsg = [NSString stringWithUTF8String:e.what()]
          ?: @"ALIGNMENT_NATIVE_UNKNOWN: native accurate alignment failed";
      NSString *code = extractAlignmentCodeFromMessage(errorMsg);
      if ([code isEqualToString:kAlignmentErrCode]) {
        code = kAlignmentErrNativeUnknown;
      }
      SherpaRejectRun(reject, code, std::string([code UTF8String]), errorMsg,
                      session->ExecutionProvider());
    } catch (...) {
      reject(kAlignmentErrNativeUnknown,
             @"ALIGNMENT_NATIVE_UNKNOWN: native accurate alignment failed",
             nil);
    }
  });
}

- (void)alignAccurateForcedCtcFromPcm:(NSString *)instanceId
                           windowText:(NSString *)windowText
                                  pcm:(JS::NativeSherpaOnnx::SpecAlignAccurateForcedCtcFromPcmPcm &)pcm
                           sampleRate:(double)sampleRate
                          granularity:(NSString *)granularity
                             language:(NSString *)language
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  // The codegen struct is only valid for the duration of this call; copy
  // everything needed before the async block.
  const auto descriptor = pcmSliceFromCodegen(
      pcm.audioBufferId(),
      pcm.startSample(),
      pcm.sampleCount());
  SherpaOnnxRunInference(@"alignment", instanceId, ^{
    std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> session;
    if (!AcquireAlignmentSession(instanceId, /*requireModel=*/true, &session, reject)) return;
    try {
      const std::string windowTextStr =
          (windowText != nil) ? std::string([windowText UTF8String]) : std::string();
      const std::string granularityStr =
          sherpaonnx::alignment::bridge::NormalizeGranularity(granularity);
      const std::string languageStr =
          (language != nil) ? std::string([language UTF8String]) : std::string();

      if (windowTextStr.empty()) {
        reject(kAlignmentErrForcedCtcFailed,
               @"ALIGNMENT_FORCED_CTC_FAILED: windowText is required.",
               nil);
        return;
      }
      if (!std::isfinite(sampleRate) || sampleRate <= 0.0) {
        reject(kAlignmentErrForcedCtcFailed,
               @"ALIGNMENT_FORCED_CTC_FAILED: sampleRate must be positive.",
               nil);
        return;
      }

      if (descriptor.audioBufferId.rfind("off_", 0) != 0) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm.audioBufferId must reference an offline audio buffer.",
               nil);
        return;
      }

      int bufferSampleRate = 0;
      int bufferNumSamples = 0;
      std::string metaErrCode;
      std::string metaErrMsg;
      if (!pa_get_offline_metadata(
              descriptor.audioBufferId,
              &bufferSampleRate,
              &bufferNumSamples,
              &metaErrCode,
              &metaErrMsg)) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm.audioBufferId was not found.",
               nil);
        return;
      }

      const int requestedSampleRate = static_cast<int>(sampleRate);
      if (bufferSampleRate != requestedSampleRate) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: sampleRate mismatch for pcm slice.",
               nil);
        return;
      }

      const int64_t endExclusive =
          static_cast<int64_t>(descriptor.startSample) +
          static_cast<int64_t>(descriptor.sampleCount);
      if (descriptor.startSample < 0 || descriptor.sampleCount <= 0 ||
          endExclusive > static_cast<int64_t>(bufferNumSamples)) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: pcm slice must be within offline buffer bounds.",
               nil);
        return;
      }

      PaOfflineSampleView pcmView;
      std::string sliceErrCode;
      std::string sliceErrMsg;
      const int sliceEnd = descriptor.startSample + descriptor.sampleCount;
      if (!pa_acquire_offline_sample_view(
              descriptor.audioBufferId, descriptor.startSample, sliceEnd, &pcmView, &sliceErrCode,
              &sliceErrMsg)) {
        // Missing: ALIGNMENT_AUDIO_BUFFER_NOT_FOUND; a file changed in place keeps its audio code.
        SoRejectIfFailed(so_offline_audio_view_error("ALIGNMENT_AUDIO_BUFFER_NOT_FOUND",
                                                     descriptor.audioBufferId, sliceErrCode,
                                                     sliceErrMsg),
                         reject);
        return;
      }
      if (pcmView.count == 0 || pcmView.data == nullptr) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: failed to resolve pcm slice from offline buffer.",
               nil);
        return;
      }

      const std::string effectiveGranularity =
          (granularityStr == "character") ? "word" : granularityStr;

      sherpa_onnx::alignment::ForcedCtcResult result;
      try {
        result = sherpa_onnx::alignment::AlignAccurateForcedCtcFromPcm(
            *session,
            windowTextStr,
            pcmView.data,
            pcmView.count,
            requestedSampleRate,
            effectiveGranularity,
            languageStr);
      } catch (const std::bad_alloc &) {
        throw;  // keep the out-of-memory mapping of the outer catch
      } catch (const std::exception &e) {
        // A run that failed off cpu keeps ALIGNMENT_PROVIDER_FAILED.
        if (sherpaonnx::IsProviderFailureMessage(e.what())) throw;
        throw std::runtime_error(
            std::string("ALIGNMENT_FORCED_CTC_FAILED: ") + e.what());
      }

      NSMutableArray *tokens = [NSMutableArray arrayWithCapacity:result.tokens.size()];
      for (const auto &token : result.tokens) {
        [tokens addObject:@{
          @"text": [NSString stringWithUTF8String:token.text.c_str()] ?: @"",
          @"startMs": @(token.start_ms),
          @"endMs": @(token.end_ms),
        }];
      }

      resolve(@{
        @"tokens": tokens,
        @"consumedTokenCount": @(result.consumed_token_count),
        @"diagnostics": @{
          @"ctcBlankRatio": @(result.diagnostics.ctc_blank_ratio),
          @"framesProcessed": @(result.diagnostics.frames_processed),
        },
      });
    } catch (const std::bad_alloc &) {
      reject(kAlignmentErrOfflineOom, kAlignmentOfflineOomMessage, nil);
    } catch (const std::exception &e) {
      NSString *errorMsg = [NSString stringWithUTF8String:e.what()]
          ?: @"ALIGNMENT_NATIVE_UNKNOWN: forced CTC alignment failed";
      NSString *code = extractAlignmentCodeFromMessage(errorMsg);
      if ([code isEqualToString:kAlignmentErrCode]) {
        code = kAlignmentErrNativeUnknown;
      }
      SherpaRejectRun(reject, code, std::string([code UTF8String]), errorMsg,
                      session->ExecutionProvider());
    } catch (...) {
      reject(kAlignmentErrNativeUnknown,
             @"ALIGNMENT_NATIVE_UNKNOWN: forced CTC alignment failed",
             nil);
    }
  });
}

@end

// Frees the alignment engines this module instance registered when it is invalidated (a JS
// reload recreates the module, and the JS side starts again without the ids of the old context).
// Engines of another module instance stay.
extern "C" void sherpaonnx_alignment_invalidate(SherpaOnnx *module) {
  SherpaAlignmentModuleState *state = SherpaAlignmentStateOf(module);
  std::unordered_set<std::string> ids;
  {
    std::lock_guard<std::mutex> lock(state->mutex);
    state->invalidated = true;
    ids.swap(state->ids);
  }
  auto &registry = sherpa_onnx::ctc_alignment::CtcAlignmentSessionRegistry::Instance();
  for (const std::string &id : ids) {
    registry.Remove(id);  // a run that holds the session finishes on it
  }
}
