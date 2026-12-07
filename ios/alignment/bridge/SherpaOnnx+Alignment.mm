#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#include "AudioRegistry.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include "../core/AlignmentBridgeUtils.h"
#include "../../../android/src/main/cpp/alignment/sherpa_onnx_ctc_alignment.hpp"
#include "../../../android/src/main/cpp/jni/model_detect/common/sherpa-onnx-model-detect.h"
#include "../../detect/native/sherpa-onnx-public-language-row-bridge.h"

#include <memory>
#include <mutex>
#include <new>
#include <cctype>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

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
static NSString *const kAlignmentErrModelLoadFailed = @"ALIGNMENT_MODEL_LOAD_FAILED";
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
static NSString *extractAlignmentCodeFromMessage(NSString *message) {
  if (message == nil) return kAlignmentErrCode;
  NSRange r = [message rangeOfString:@":"];
  if (r.location == NSNotFound || r.location == 0) return kAlignmentErrCode;
  NSString *prefix = [[message substringToIndex:r.location]
      stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
  if ([prefix hasPrefix:@"ALIGNMENT_"]) {
    return prefix;
  }
  return kAlignmentErrCode;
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

- (void)alignOfflineTextToAudio:(NSString *)textInBufferId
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

  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
    // The provider of this call only (TakeAlignmentExecutionProvider is per thread).
    (void)sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider();
    (void)sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport();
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
        if (!txt_acquire_offline_text_view(textId, /*allowEmpty=*/false, &textView, &viewCode, &viewMsg) ||
            textView.bytes == 0 || textView.data == nullptr) {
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
        std::string modelPathStr = sherpaonnx::alignment::bridge::ParseAlignmentModelPath(options);
        const std::string vocabPathStr = sherpaonnx::alignment::bridge::ParseAlignmentVocabPath(options);
        const std::string providerStr = sherpaonnx::alignment::bridge::ParseAlignmentProvider(options);
        const int32_t numThreads = sherpaonnx::alignment::bridge::ParseAlignmentNumThreads(options);
        const std::string segmentationSource = sherpaonnx::alignment::bridge::ParseSegmentationSource(options);
        if (segmentationSource == "vad") {
          if (granularityStr == "character") {
            reject(kSegmentErrInvalidArgument, @"accurate+vad supports only sentence or word granularity", nil);
            return;
          }
          const std::string segSourceId = sherpaonnx::alignment::bridge::ParseSegmentationBufferId(options);
          if (segSourceId.find("seg_off_") != 0) {
            reject(kSegmentErrBufferKindMismatch,
                   [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*), got: %s", segSourceId.c_str()],
                   nil);
            return;
          }
          const int minAnchors = sherpaonnx::alignment::bridge::ParseMinAnchors(options, 2);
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
          if ((int)anchors.size() < minAnchors) {
            std::lock_guard<std::mutex> segLock(g_seg_mutex);
            if (outputEntry->segments.size() > 0) {
              reject(kSegmentErrInvalidState,
                     [NSString stringWithFormat:@"Offline segment buffer already populated: %@", segmentOutBufferId],
                     nil);
              return;
            }
            outputEntry->segments.clear();
            NSString *warningCode = anchors.empty()
                ? @"ALIGNMENT_EMPTY_VAD_ANCHORS"
                : @"ALIGNMENT_BELOW_MIN_VAD_ANCHORS";
            resolve(@{
              @"outputSegmentBufferId": segmentOutBufferId,
              @"segmentsWritten": @(0),
              @"warningCode": warningCode,
              @"vadAnchorCount": @((int)anchors.size()),
              @"minAnchorsApplied": @(minAnchors),
            });
            return;
          }
          PaOfflineSampleView pcmView;
          std::string pcmErrCode;
          std::string pcmErrMsg;
          if (!pa_acquire_offline_sample_view(audioId, -1, -1, &pcmView, &pcmErrCode, &pcmErrMsg) ||
              pcmView.count == 0 || pcmView.data == nullptr) {
            reject(kAlignmentErrAudioBufferEmpty,
                   [NSString stringWithFormat:@"Offline audio buffer is empty: %@", audioInBufferId],
                   nil);
            return;
          }
          const int pcmSampleRate = pcmView.sampleRate;
          const int pcmCount = static_cast<int>(pcmView.count);
          const auto units = splitTextUnits(inputText, granularityStr);
          const auto mapped = mapUnitsToAnchorsMonotonicWeight(units, anchors);
          const size_t unmappedCount = std::count_if(mapped.begin(), mapped.end(), [](const auto &group) {
            return group.empty();
          });
          std::vector<SegRecord> records;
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
            const int start = std::max(0, std::min(anchor.startSample, pcmCount));
            const int end = std::max(start, std::min(anchor.endSample, pcmCount));
            if (end <= start) continue;
            sherpa_onnx::alignment::AlignmentResult chunkResult;
            try {
              chunkResult = sherpa_onnx::alignment::AlignAccurateFromPcm(
                  modelPathStr,
                  textJoined,
                  pcmView.data + start,
                  end - start,
                  pcmSampleRate,
                  granularityStr,
                  vocabPathStr,
                  providerStr,
                  numThreads);
            } catch (const std::bad_alloc &) {
              throw;  // keep the out-of-memory mapping of the outer catch
            } catch (const std::exception &e) {
              throw std::runtime_error(
                  std::string("ALIGNMENT_CONSTRAINED_ACCURATE_FAILED: constrained accurate run failed for anchor ") +
                  std::to_string(i) + ": " + e.what());
            }
            const std::string timingMode = alignmentTimingModeToSegmentTimingMode(chunkResult.timing_mode, "accurate");
            for (size_t itemIndex = 0; itemIndex < chunkResult.subtitles.size(); ++itemIndex) {
              const auto &item = chunkResult.subtitles[itemIndex];
              const int localStart = std::max(0, static_cast<int>(std::round(item.start_s * pcmSampleRate)));
              const int localEnd = std::max(localStart, static_cast<int>(std::round(item.end_s * pcmSampleRate)));
              const int startSample = std::max(start, std::min(start + localStart, end));
              const int endSample = std::max(startSample, std::min(start + localEnd, end));
              SegRecord r;
              r.id = "seg_align_acc_vad_" + std::to_string(i) + "_" + std::to_string(itemIndex) + "_" +
                     std::to_string(startSample) + "_" + std::to_string(endSample);
              r.kind = "alignment";
              r.sourceAudioBufferId = audioId;
              r.startSample = startSample;
              r.endSample = endSample;
              r.sampleRate = inputSampleRate;
              r.durationUs = seg_frames_to_us(std::max(0, endSample - startSample), inputSampleRate);
              NSDictionary *tokenMetadata = @{
                @"constraintSource": @"vad",
                @"constraintMode": @"hard",
                @"mappingStrategy": @"vadMonotonicWeightDP",
                @"textUnitCount": @(units.size()),
                @"vadAnchorCount": @(anchors.size()),
                @"mappedUnitCount": @(group.size()),
                @"unmappedVadAnchorCount": @(unmappedCount),
                @"minAnchorsApplied": @(minAnchors),
              };
              NSDictionary *payload = @{
                @"text": [NSString stringWithUTF8String:item.text.c_str()] ?: @"",
                @"timingMode": [NSString stringWithUTF8String:timingMode.c_str()] ?: @"accurate",
                @"granularity": [NSString stringWithUTF8String:granularityStr.c_str()] ?: @"sentence",
                @"tokenMetadata": tokenMetadata,
              };
              NSData *payloadData = [NSJSONSerialization dataWithJSONObject:payload options:0 error:nil];
              if (payloadData != nil) {
                r.payloadJson.assign((const char *)payloadData.bytes, payloadData.length);
              }
              records.push_back(std::move(r));
            }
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
            @"executionProvider": SherpaExecutionProviderString(
                sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider()),
            @"providerAttempts": SherpaProviderAttempts(
                sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport()),
          });
          return;
        }
        PaOfflineSampleView pcmView;
        std::string pcmErrCode;
        std::string pcmErrMsg;
        if (!pa_acquire_offline_sample_view(audioId, -1, -1, &pcmView, &pcmErrCode, &pcmErrMsg) ||
            pcmView.count == 0 || pcmView.data == nullptr) {
          reject(kAlignmentErrAudioBufferEmpty,
                 [NSString stringWithFormat:@"Offline audio buffer is empty: %@", audioInBufferId],
                 nil);
          return;
        }
        result = sherpa_onnx::alignment::AlignAccurateFromPcm(
            modelPathStr,
            inputText,
            pcmView.data,
            pcmView.count,
            pcmView.sampleRate,
            granularityStr,
            vocabPathStr,
            providerStr,
            numThreads);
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
          @"executionProvider": SherpaExecutionProviderString(
              sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider()),
            @"providerAttempts": SherpaProviderAttempts(
                sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport()),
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
        @"executionProvider": SherpaExecutionProviderString(
            sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider()),
            @"providerAttempts": SherpaProviderAttempts(
                sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport()),
      });
    } catch (const std::bad_alloc &) {
      reject(kAlignmentErrOfflineOom, kAlignmentOfflineOomMessage, nil);
    } catch (const std::exception &e) {
      NSString *errorMsg = [NSString stringWithUTF8String:e.what()] ?: @"Alignment failed";
      SherpaRejectRun(reject, kAlignmentErrCode,
                      std::string([extractAlignmentCodeFromMessage(errorMsg) UTF8String]), errorMsg,
                      sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider(),
                      sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport());
    } catch (...) {
      reject(kAlignmentErrCode, @"Alignment failed", nil);
    }
  });
}

- (void)alignAccurateFromPcm:(NSString *)modelPath
                         text:(NSString *)text
                          pcm:(JS::NativeSherpaOnnx::SpecAlignAccurateFromPcmPcm &)pcm
                   sampleRate:(double)sampleRate
                  granularity:(NSString *)granularity
                     language:(NSString *)language
                    vocabPath:(NSString *)vocabPath
                     provider:(NSString *)provider
                   numThreads:(NSNumber *)numThreads
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
  // The codegen struct is only valid for the duration of this call; copy
  // everything needed before the async block.
  const auto descriptor = pcmSliceFromCodegen(
      pcm.audioBufferId(),
      pcm.startSample(),
      pcm.sampleCount());
  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
    // The provider of this call only (TakeAlignmentExecutionProvider is per thread).
    (void)sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider();
    (void)sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport();
    try {
      const std::string modelPathStr =
          (modelPath != nil) ? std::string([modelPath UTF8String]) : std::string();
      const std::string textStr =
          (text != nil) ? std::string([text UTF8String]) : std::string();
      const std::string granularityStr =
          sherpaonnx::alignment::bridge::NormalizeGranularity(granularity);
      const std::string languageStr =
          (language != nil) ? std::string([language UTF8String]) : std::string();
      const std::string vocabPathStr =
          (vocabPath != nil) ? std::string([vocabPath UTF8String]) : std::string();
      NSString *providerTrimmed = provider != nil
          ? [provider stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
          : @"";
      const std::string providerStr =
          (providerTrimmed != nil && providerTrimmed.length > 0)
              ? std::string([providerTrimmed UTF8String])
              : std::string();
      const int32_t numThreadsValue =
          sherpaonnx::alignment::bridge::ParseOptionalNumThreads(numThreads);
        (void)languageStr;

      if (modelPathStr.empty()) {
        reject(kAlignmentErrModelLoadFailed,
               @"ALIGNMENT_MODEL_LOAD_FAILED: modelPath is required.",
               nil);
        return;
      }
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
              &sliceErrMsg) ||
          pcmView.count == 0 || pcmView.data == nullptr) {
        reject(kAlignmentErrAnchorOutOfRange,
               @"ALIGNMENT_ANCHOR_OUT_OF_RANGE: failed to resolve pcm slice from offline buffer.",
               nil);
        return;
      }

      sherpa_onnx::alignment::AlignmentResult result;
      try {
        result = sherpa_onnx::alignment::AlignAccurateFromPcm(
            modelPathStr,
            textStr,
            pcmView.data,
            pcmView.count,
            requestedSampleRate,
            granularityStr,
            vocabPathStr,
            providerStr,
            numThreadsValue);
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
        @"executionProvider": SherpaExecutionProviderString(
            sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider()),
            @"providerAttempts": SherpaProviderAttempts(
                sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport()),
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
                      sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider(),
                      sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport());
    } catch (...) {
      reject(kAlignmentErrNativeUnknown,
             @"ALIGNMENT_NATIVE_UNKNOWN: native accurate alignment failed",
             nil);
    }
  });
}

- (void)alignAccurateForcedCtcFromPcm:(NSString *)modelPath
                           windowText:(NSString *)windowText
                                  pcm:(JS::NativeSherpaOnnx::SpecAlignAccurateForcedCtcFromPcmPcm &)pcm
                           sampleRate:(double)sampleRate
                          granularity:(NSString *)granularity
                             language:(NSString *)language
                            vocabPath:(NSString *)vocabPath
                             provider:(NSString *)provider
                           numThreads:(NSNumber *)numThreads
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
  // The codegen struct is only valid for the duration of this call; copy
  // everything needed before the async block.
  const auto descriptor = pcmSliceFromCodegen(
      pcm.audioBufferId(),
      pcm.startSample(),
      pcm.sampleCount());
  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
    // The provider of this call only (TakeAlignmentExecutionProvider is per thread).
    (void)sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider();
    (void)sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport();
    try {
      const std::string modelPathStr =
          (modelPath != nil) ? std::string([modelPath UTF8String]) : std::string();
      const std::string windowTextStr =
          (windowText != nil) ? std::string([windowText UTF8String]) : std::string();
      const std::string granularityStr =
          sherpaonnx::alignment::bridge::NormalizeGranularity(granularity);
      const std::string languageStr =
          (language != nil) ? std::string([language UTF8String]) : std::string();
      const std::string vocabPathStr =
          (vocabPath != nil) ? std::string([vocabPath UTF8String]) : std::string();
      NSString *providerTrimmed = provider != nil
          ? [provider stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
          : @"";
      const std::string providerStr =
          (providerTrimmed != nil && providerTrimmed.length > 0)
              ? std::string([providerTrimmed UTF8String])
              : std::string();
      const int32_t numThreadsValue =
          sherpaonnx::alignment::bridge::ParseOptionalNumThreads(numThreads);

      if (modelPathStr.empty()) {
        reject(kAlignmentErrModelLoadFailed,
               @"ALIGNMENT_MODEL_LOAD_FAILED: modelPath is required.",
               nil);
        return;
      }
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
              &sliceErrMsg) ||
          pcmView.count == 0 || pcmView.data == nullptr) {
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
            modelPathStr,
            windowTextStr,
            pcmView.data,
            pcmView.count,
            requestedSampleRate,
            effectiveGranularity,
            languageStr,
            vocabPathStr,
            providerStr,
            numThreadsValue);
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
        @"executionProvider": SherpaExecutionProviderString(
            sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider()),
            @"providerAttempts": SherpaProviderAttempts(
                sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport()),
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
                      sherpa_onnx::ctc_alignment::TakeAlignmentExecutionProvider(),
                      sherpa_onnx::ctc_alignment::TakeAlignmentProviderReport());
    } catch (...) {
      reject(kAlignmentErrNativeUnknown,
             @"ALIGNMENT_NATIVE_UNKNOWN: forced CTC alignment failed",
             nil);
    }
  });
}

@end
