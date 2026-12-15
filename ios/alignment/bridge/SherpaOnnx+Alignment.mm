#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#include "SoLifecycleGuard.h"
#include "AudioRegistry.h"
#include "OfflineRunCodes.h"
#include "SoReject.h"
#include "SoShutdown.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include "../core/AlignmentBridgeState.h"
#include "../core/AlignmentBridgeUtils.h"
#include "SoOptionMap.h"
#include "sherpa-onnx-alignment-init.h"
#include "../../../android/src/main/cpp/alignment/sherpa_onnx_alignment_engine.hpp"
#include "../../../android/src/main/cpp/alignment/sherpa_onnx_ctc_alignment.hpp"
#include "../../../android/src/main/cpp/jni/model_detect/common/sherpa-onnx-model-detect.h"
#include "../../detect/native/sherpa-onnx-public-language-row-bridge.h"
#import "../../detect/native/sherpa-onnx-paths-dict-bridge.h"
#include "sherpa-onnx-model-path-fill.h"

#include <atomic>
#import <React/RCTLog.h>
#include <memory>
#include <mutex>
#include <new>
#include <cctype>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "init/SoGuardedReinit.h"
#include "SoObjC.h"

namespace {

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
    @"modelType": @(sherpaonnx::AlignmentModelKindToString(result.selectedKind)),
  } mutableCopy];
  if (NSDictionary *paths = sherpaonnx::detect::bridge::PathsMapToNSDictionary(
          sherpaonnx::AlignmentModelPathsToStringMap(result.paths))) {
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
static NSString *const kAlignmentErrBufferNotFound = @"ALIGNMENT_BUFFER_NOT_FOUND";
static NSString *const kAlignmentErrBufferKindMismatch = @"ALIGNMENT_BUFFER_KIND_MISMATCH";
static NSString *const kAlignmentErrBufferEmpty = @"ALIGNMENT_BUFFER_EMPTY";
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
// The code of a failed run: a coded failure keeps its code, a run that failed off cpu its
// `ALIGNMENT_PROVIDER_FAILED` (shared sherpaonnx::ProviderFailureCode), anything else `fallback`.
static NSString *alignmentCodeOf(const std::exception &e, NSString *fallback) {
  if (const auto *coded = dynamic_cast<const SoCodedError *>(&e)) {
    return [NSString stringWithUTF8String:coded->code().c_str()] ?: fallback;
  }
  const std::string provider = sherpaonnx::ProviderFailureCode(e.what());
  if (!provider.empty()) return [NSString stringWithUTF8String:provider.c_str()] ?: fallback;
  return fallback;
}

using AlignmentLease = sherpaonnx::SoEngineLease<sherpaonnx::AlignmentEngine>;

// The lease of the engine for a call that starts to run (on the engine's queue): none after
// rejecting ALIGNMENT_INVALID_ARGUMENT (blank id) / ALIGNMENT_INSTANCE_NOT_FOUND (never initialized,
// destroyed, or its re-init failed). The engine may have no model: the accurate paths ask for the
// session through RequireSession() (ALIGNMENT_MODEL_MISSING).
static AlignmentLease AcquireAlignmentOrReject(NSString *instanceId, RCTPromiseRejectBlock reject) {
  const std::string iid = InstanceIdOf(instanceId);
  sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  AlignmentLease lease = AlignmentEngines().acquire(iid, &status);
  if (!lease) {
    const sherpaonnx::SoInitError error = sherpaonnx::SoRegistryError(status, "alignment", iid);
    SoRejectInitError(reject, sherpaonnx::kAlignmentCodes, error);
  }
  return lease;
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
  const SoLifecycleGuard guard{reject, sherpaonnx::kAlignmentCodes, SoLifecycleGuard::Init};
  try {
  const std::string iid = InstanceIdOf(instanceId);
  if (const sherpaonnx::SoInitError invalid = sherpaonnx::SoCheckInstanceId(iid); invalid.failed()) {
    SherpaRejectInitFailure(reject, sherpaonnx::kAlignmentCodes.codeFor(invalid.kind), invalid.message, "");
    return;
  }
  // A converter only: the keys are the public option names (the envelope plus the rows of
  // alignment/sherpa-onnx-alignment-init.h, guarded by jest against the spec); an option the
  // caller did not set is not in the map.
  sherpaonnx::OptionMap optionMap;
  std::string convertError;
  if (!SoOptionMapFromDictionary(options, &optionMap, &convertError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kAlignmentCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            convertError, "");
    return;
  }
  sherpaonnx::OptionMap pathMap;
  if (!SoModelPathsFromObject(options[@"modelPaths"], &pathMap, &convertError)) {
    SherpaRejectInitFailure(reject, sherpaonnx::kAlignmentCodes.codeFor(sherpaonnx::SoInitErrorKind::kInvalidOption),
                            convertError, "");
    return;
  }

  guard.enqueue(@"alignment", ^{
  // Resolved first (a failure leaves the old engine untouched); then the registry re-inits the id:
  // busy check, close, (no live pipeline to stop), drain, release, load
  // (common/init/SoEngineRegistry.h). An init of an id that exists is a re-init.
  @try {
    sherpaonnx::AlignmentEngineConfig config;
    sherpaonnx::SoInitError error = sherpaonnx::ResolveAlignmentInit(optionMap, pathMap, &config);
    sherpaonnx::AlignmentInitializeResult load;
    if (!error.failed()) {
      error = sherpaonnx::SoReinitGuarded(
        AlignmentEngines(), "alignment", iid,
        [&](sherpaonnx::AlignmentEngine &engine) {
            load = engine.Initialize(config);
            return load.success;
          },
        sherpaonnx::SoNoQuiesce(), [&] { return sherpaonnx::AlignmentLoadError(load); });
    }
    if (error.failed()) {
      RCTLogWarn(@"[SherpaOnnx:alignment] initializeAlignment failed: %s", error.message.c_str());
      SherpaRejectInitFailure(reject, sherpaonnx::kAlignmentCodes.codeFor(error.kind), error.message,
                              load.providerReport);
      return;
    }
    NSMutableDictionary *out = [@{
      @"instanceId": instanceId ?: @"",
      @"hasModel": @(config.hasModel),
    } mutableCopy];
    if (config.hasModel) {
      if (!config.vocabPath.empty()) {
        out[@"vocabPath"] = [NSString stringWithUTF8String:config.vocabPath.c_str()] ?: @"";
      }
      out[@"executionProvider"] = SherpaExecutionProviderString(load.executionProvider);
      out[@"providerAttempts"] = SherpaProviderAttempts(load.providerReport);
    }
    resolve(out);
  } @catch (NSException *ex) {
    SherpaRejectInitFailure(reject, sherpaonnx::kAlignmentCodes.codeFor(sherpaonnx::SoInitErrorKind::kLoad),
                            [ex.reason UTF8String] ?: "alignment load failed", "");
  } @catch (...) {
    SherpaRejectInitFailure(reject, sherpaonnx::kAlignmentCodes.codeFor(sherpaonnx::SoInitErrorKind::kLoad),
                            "unexpected native error", "");
  }
  });
  } catch (...) {
    guard.rejectException();
  }
}

// Destroy, deferred-free: the id is gone at once (a new use is ALIGNMENT_INSTANCE_NOT_FOUND), the
// engine (its session) is released when its last running use ends. Never waits, never busy; an
// unknown id resolves, a blank id is ALIGNMENT_INVALID_ARGUMENT. The JS engine waits for its own
// calls before it calls this.
- (void)destroyAlignment:(NSString *)instanceId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
  const SoLifecycleGuard guard{reject, sherpaonnx::kAlignmentCodes, SoLifecycleGuard::Destroy};
  try {
  guard.enqueue(@"alignment", ^{
    const std::string iid = InstanceIdOf(instanceId);
    sherpaonnx::SoRegistryStatus status = sherpaonnx::SoRegistryStatus::kOk;
  if (!SoRemoveOrReject(reject, sherpaonnx::kAlignmentCodes, AlignmentEngines(), iid,
                        sherpaonnx::SoNoQuiesce(), &status)) {
    return;
  }
    if (status == sherpaonnx::SoRegistryStatus::kInvalidId) {
      const sherpaonnx::SoInitError error = sherpaonnx::SoRegistryError(status, "alignment", iid);
      SoRejectInitError(reject, sherpaonnx::kAlignmentCodes, error);
      return;
    }
    resolve(nil);
  });
  } catch (...) {
    guard.rejectException();
  }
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
  // The engine is looked up when the call starts to run, on the engine's queue: a destroy that
  // lands before that rejects the call, one that lands later cannot free the session under it
  // (the call holds its own reference).
  SherpaOnnxRunInference(@"alignment", instanceId, ^{
    // The instance first, under a lease for the whole run (the engine may have no model).
    AlignmentLease engine = AcquireAlignmentOrReject(instanceId, reject);
    if (!engine) return;
    // Match Android: trim each id immediately before validating that buffer, audio first.
    // Kotlin/JVM Char.isWhitespace = Character.isWhitespace || Character.isSpaceChar.
    // Include the non-breaking spaces and information separators, exclude NEL.
    static NSCharacterSet *const whitespace = [NSCharacterSet characterSetWithCharactersInString:
        @"\x09\x0A\x0B\x0C\x0D\x1C\x1D\x1E\x1F\x20\u00A0\u1680"
         "\u2000\u2001\u2002\u2003\u2004\u2005\u2006\u2007\u2008\u2009\u200A"
         "\u2028\u2029\u202F\u205F\u3000"];
    NSString *audioBuffer = [audioInBufferId stringByTrimmingCharactersInSet:whitespace];
    if (audioBuffer.length == 0) {
      reject(kAlignmentErrBufferNotFound, @"audioInBufferId is required", nil);
      return;
    }
    std::string executionProvider;
    try {
      const std::string audioId = Utf8FromNSString(audioBuffer);

      // The one order of the offline runs (common/OfflineRunCodes.h): the audio input (kind,
      // existence, not empty), then the text input.
      int inputSampleRate = 0;
      int inputNumSamples = 0;
      {
        PaOfflineSampleView audioCheck;
        if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kAlignment, audioId, -1, -1,
                                                      &audioCheck),
                             reject)) {
          return;
        }
        inputSampleRate = audioCheck.sampleRate;
        inputNumSamples = static_cast<int>(audioCheck.count);
      }

      NSString *textBuffer = [textInBufferId stringByTrimmingCharactersInSet:whitespace];
      if (textBuffer.length == 0) {
        reject(kAlignmentErrBufferNotFound, @"textInBufferId is required", nil);
        return;
      }
      const std::string textId = Utf8FromNSString(textBuffer);
      if (textId.find("txt_off_") != 0) {
        reject(kAlignmentErrBufferKindMismatch,
               [NSString stringWithFormat:@"Expected offline text buffer (txt_off_*), got: %@", textInBufferId],
               nil);
        return;
      }

      {
        std::lock_guard<std::mutex> txtLock(g_txt_mutex);
        auto it = g_txt_offline.find(textId);
        if (it == g_txt_offline.end()) {
          if (g_txt_live.find(textId) != g_txt_live.end()) {
            reject(kAlignmentErrBufferKindMismatch,
                   [NSString stringWithFormat:@"Expected offline text buffer (txt_off_*), got live buffer: %@", textInBufferId],
                   nil);
          } else {
            reject(kAlignmentErrBufferNotFound,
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
          reject(kAlignmentErrBufferNotFound,
                 [NSString stringWithFormat:@"Offline text buffer not found: %@", textInBufferId],
                 nil);
          return;
        }
        if (textView.bytes == 0 || textView.data == nullptr) {
          reject(kAlignmentErrBufferEmpty,
                 [NSString stringWithFormat:@"Offline text buffer is empty or not populated: %@", textInBufferId],
                 nil);
          return;
        }
        inputText.assign(textView.data, textView.bytes);
      }

      NSString *segmentOutBuffer = [segmentOutBufferId stringByTrimmingCharactersInSet:whitespace];
      if (segmentOutBuffer.length == 0) {
        reject(kSegmentErrInvalidArgument, @"segmentOutBufferId is required", nil);
        return;
      }
      const std::string segmentOutId = Utf8FromNSString(segmentOutBuffer);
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
      // The segment output is still empty (shared preflight, SEGMENT_INVALID_STATE otherwise),
      // taken outside the registry lock.
      if (SoRejectIfFailed(so_check_offline_segment_out(so_offline_run::kAlignment, segmentOutId),
                           reject)) {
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
        // ALIGNMENT_MODEL_MISSING when the engine was created without a model.
        auto &session = engine->RequireSession();
        executionProvider = session.ExecutionProvider();
        PaOfflineSampleView pcmView;
        if (SoRejectIfFailed(so_acquire_offline_input(so_offline_run::kAlignment, audioId, -1, -1,
                                                      &pcmView),
                             reject)) {
          return;
        }
        result = sherpa_onnx::alignment::AlignAccurateFromPcm(
            session,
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
            @"outputSegmentBufferId": segmentOutBuffer,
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
          @"outputSegmentBufferId": segmentOutBuffer,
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
        @"outputSegmentBufferId": segmentOutBuffer,
        @"segmentsWritten": @((int)records.size()),
      });
    } catch (const std::bad_alloc &) {
      reject(kAlignmentErrOfflineOom, kAlignmentOfflineOomMessage, nil);
    } catch (const std::exception &e) {
      NSString *errorMsg = [NSString stringWithUTF8String:e.what()] ?: @"Alignment failed";
      SherpaRejectRun(reject, kAlignmentErrCode,
                      std::string([alignmentCodeOf(e, kAlignmentErrCode) UTF8String]), errorMsg,
                      executionProvider);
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
    // The instance first, under a lease for the whole run.
    AlignmentLease engine = AcquireAlignmentOrReject(instanceId, reject);
    if (!engine) return;
    std::string executionProvider;
    try {
      // ALIGNMENT_MODEL_MISSING when the engine was created without a model.
      auto &session = engine->RequireSession();
      executionProvider = session.ExecutionProvider();
      const std::string textStr =
          (text != nil) ? std::string([text UTF8String]) : std::string();
      const std::string granularityStr =
          sherpaonnx::alignment::bridge::NormalizeGranularity(granularity);
      const std::string languageStr =
          (language != nil) ? std::string([language UTF8String]) : std::string();
        (void)languageStr;

      if (textStr.empty()) {
        reject(kAlignmentErrNativeAccurateFailed,
               @"text must not be empty.",
               nil);
        return;
      }
      if (!std::isfinite(sampleRate) || sampleRate <= 0.0) {
        reject(kAlignmentErrNativeAccurateFailed,
               @"sampleRate must be positive.",
               nil);
        return;
      }

      if (descriptor.audioBufferId.rfind("off_", 0) != 0) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"pcm.audioBufferId must reference an offline audio buffer.",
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
               @"pcm.audioBufferId was not found.",
               nil);
        return;
      }

      const int requestedSampleRate = static_cast<int>(sampleRate);
      if (bufferSampleRate != requestedSampleRate) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"sampleRate mismatch for pcm slice.",
               nil);
        return;
      }

      const int64_t endExclusive =
          static_cast<int64_t>(descriptor.startSample) +
          static_cast<int64_t>(descriptor.sampleCount);
      if (descriptor.startSample < 0 || descriptor.sampleCount <= 0 ||
          endExclusive > static_cast<int64_t>(bufferNumSamples)) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"pcm slice must be within offline buffer bounds.",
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
        // Missing: ALIGNMENT_BUFFER_NOT_FOUND; a file changed in place keeps its audio code.
        SoRejectIfFailed(so_offline_audio_view_error("ALIGNMENT_BUFFER_NOT_FOUND",
                                                     descriptor.audioBufferId, sliceErrCode,
                                                     sliceErrMsg),
                         reject);
        return;
      }
      if (pcmView.count == 0 || pcmView.data == nullptr) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"failed to resolve pcm slice from offline buffer.",
               nil);
        return;
      }

      sherpa_onnx::alignment::AlignmentResult result;
      try {
        result = sherpa_onnx::alignment::AlignAccurateFromPcm(
            session,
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
        throw SoCodedError("ALIGNMENT_NATIVE_ACCURATE_FAILED", e.what());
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
          ?: @"Native accurate alignment failed";
      NSString *code = alignmentCodeOf(e, kAlignmentErrNativeUnknown);
      SherpaRejectRun(reject, code, std::string([code UTF8String]), errorMsg, executionProvider);
    } catch (...) {
      reject(kAlignmentErrNativeUnknown,
             @"Native accurate alignment failed",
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
    // The instance first, under a lease for the whole run.
    AlignmentLease engine = AcquireAlignmentOrReject(instanceId, reject);
    if (!engine) return;
    std::string executionProvider;
    try {
      // ALIGNMENT_MODEL_MISSING when the engine was created without a model.
      auto &session = engine->RequireSession();
      executionProvider = session.ExecutionProvider();
      const std::string windowTextStr =
          (windowText != nil) ? std::string([windowText UTF8String]) : std::string();
      const std::string granularityStr =
          sherpaonnx::alignment::bridge::NormalizeGranularity(granularity);
      const std::string languageStr =
          (language != nil) ? std::string([language UTF8String]) : std::string();

      if (windowTextStr.empty()) {
        reject(kAlignmentErrForcedCtcFailed,
               @"windowText is required.",
               nil);
        return;
      }
      if (!std::isfinite(sampleRate) || sampleRate <= 0.0) {
        reject(kAlignmentErrForcedCtcFailed,
               @"sampleRate must be positive.",
               nil);
        return;
      }

      if (descriptor.audioBufferId.rfind("off_", 0) != 0) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"pcm.audioBufferId must reference an offline audio buffer.",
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
               @"pcm.audioBufferId was not found.",
               nil);
        return;
      }

      const int requestedSampleRate = static_cast<int>(sampleRate);
      if (bufferSampleRate != requestedSampleRate) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"sampleRate mismatch for pcm slice.",
               nil);
        return;
      }

      const int64_t endExclusive =
          static_cast<int64_t>(descriptor.startSample) +
          static_cast<int64_t>(descriptor.sampleCount);
      if (descriptor.startSample < 0 || descriptor.sampleCount <= 0 ||
          endExclusive > static_cast<int64_t>(bufferNumSamples)) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"pcm slice must be within offline buffer bounds.",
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
        // Missing: ALIGNMENT_BUFFER_NOT_FOUND; a file changed in place keeps its audio code.
        SoRejectIfFailed(so_offline_audio_view_error("ALIGNMENT_BUFFER_NOT_FOUND",
                                                     descriptor.audioBufferId, sliceErrCode,
                                                     sliceErrMsg),
                         reject);
        return;
      }
      if (pcmView.count == 0 || pcmView.data == nullptr) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"failed to resolve pcm slice from offline buffer.",
               nil);
        return;
      }

      const std::string effectiveGranularity =
          (granularityStr == "character") ? "word" : granularityStr;

      sherpa_onnx::alignment::ForcedCtcResult result;
      try {
        result = sherpa_onnx::alignment::AlignAccurateForcedCtcFromPcm(
            session,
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
        throw SoCodedError("ALIGNMENT_FORCED_CTC_FAILED", e.what());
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
          ?: @"Forced CTC alignment failed";
      NSString *code = alignmentCodeOf(e, kAlignmentErrNativeUnknown);
      SherpaRejectRun(reject, code, std::string([code UTF8String]), errorMsg, executionProvider);
    } catch (...) {
      reject(kAlignmentErrNativeUnknown,
             @"Forced CTC alignment failed",
             nil);
    }
  });
}

@end

// Releases the alignment engines when the module is invalidated (a JS reload recreates the module,
// and the JS side starts again without the ids of the old context). The shutdown drains the runs
// that still hold an engine (bounded); an init that is still running finds the registry shut down
// when it finishes and releases what it loaded.
extern "C" void sherpaonnx_alignment_invalidate(void) {
  SoShutdownEngines("Alignment", AlignmentEngines());
}
