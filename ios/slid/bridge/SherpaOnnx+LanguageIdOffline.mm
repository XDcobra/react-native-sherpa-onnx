#import "../../SherpaOnnx.h"
#import "../../lifecycle/SherpaOnnxInferenceQueue.h"
#import <React/RCTLog.h>

#include "AudioRegistry.h"
#include "SegmentRegistry.h"
#include "../core/LanguageIdBridgeState.h"

#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"

namespace {

}  // namespace

@implementation SherpaOnnx (LanguageIdOffline)

- (void)initializeLanguageId:(NSString *)instanceId
                     options:(JS::NativeSherpaOnnx::LanguageIdInitBridgeOptions &)options
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  reject = SherpaInitReject(reject);
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }

  NSString *encoder = options.encoder();
  NSString *decoder = options.decoder();
  if (encoder == nil || [encoder length] == 0 || decoder == nil || [decoder length] == 0) {
    reject(@"LANGUAGE_ID_INIT_FAILED", @"encoder and decoder paths are required", nil);
    return;
  }

  const std::string instanceIdStr = [instanceId UTF8String];
  const std::string encoderStr = [encoder UTF8String];
  const std::string decoderStr = [decoder UTF8String];

  const int32_t tailPaddings = options.tailPaddings().has_value()
      ? static_cast<int32_t>(options.tailPaddings().value())
      : -1;
  const int32_t numThreads = options.numThreads().has_value()
      ? std::max<int32_t>(1, static_cast<int32_t>(options.numThreads().value()))
      : 1;
  const bool debug = options.debug().has_value() ? options.debug().value() : false;
  std::string provider = "cpu";
  if (options.provider() != nil && [options.provider() length] > 0) {
    provider = [options.provider() UTF8String];
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"languageId", instanceId), ^{
    @try {
      auto wrapper = std::make_shared<sherpaonnx::SpokenLanguageIdWrapper>();
      const auto init = wrapper->initialize(
          encoderStr, decoderStr, tailPaddings, numThreads, provider, debug);
      if (!init.success) {
        NSString *msg = init.error.empty()
            ? @"Failed to create SpokenLanguageIdWrapper"
            : [NSString stringWithUTF8String:init.error.c_str()];
        if (init.outOfMemory) {
        SherpaRejectOutOfMemory(reject, @"LANGUAGE_ID_OUT_OF_MEMORY", msg, init.providerReport);
      } else {
        SherpaRejectInit(reject, @"LANGUAGE_ID_INIT_FAILED", msg, init.providerReport);
      }
        return;
      }

      auto state = std::make_shared<sherpaonnx::language_id::bridge::LanguageIdInstanceState>();
      state->wrapper = std::move(wrapper);
      state->numThreads = numThreads;
      state->provider = provider;

      {
        std::lock_guard<std::mutex> lock(
            sherpaonnx::language_id::bridge::g_language_id_mutex);
        sherpaonnx::language_id::bridge::g_language_id_instances[instanceIdStr] = state;
      }

      resolve(@{
        @"success": @YES,
        @"executionProvider": SherpaExecutionProviderString(init.executionProvider),
      @"providerAttempts": SherpaProviderAttempts(init.providerReport),
      });
    } @catch (NSException *exception) {
      reject(@"LANGUAGE_ID_INIT_FAILED",
             [NSString stringWithFormat:@"Language ID init failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"LANGUAGE_ID_INIT_FAILED",
             [NSString stringWithFormat:@"Language ID init failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

- (void)identifyLanguageOffline:(NSString *)instanceId
                  audioBufferId:(NSString *)audioBufferId
                    startSample:(NSNumber *)startSample
                      endSample:(NSNumber *)endSample
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (audioBufferId == nil || [audioBufferId length] == 0) {
    reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND", @"audioBufferId is required", nil);
    return;
  }

  const bool hasStart = startSample != nil;
  const bool hasEnd = endSample != nil;
  if (hasStart != hasEnd) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
           @"startSample and endSample must both be provided or both omitted",
           nil);
    return;
  }

  const std::string instanceIdStr = [instanceId UTF8String];
  const std::string audioInId = [audioBufferId UTF8String];

  if (audioInId.find("off_") != 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline audio buffer (off_*), got: %@", audioBufferId],
           nil);
    return;
  }

  auto state = sherpaonnx::language_id::bridge::LookupLanguageId(instanceIdStr);
  if (!state || !state->isReady()) {
    reject(@"LANGUAGE_ID_NOT_INITIALIZED",
           [NSString stringWithFormat:@"SLID instance not found: %@", instanceId],
           nil);
    return;
  }

  int inSampleRate = 0;
  int inNumSamples = 0;
  std::string errCode;
  std::string errMsg;
  if (!pa_get_offline_metadata(audioInId, &inSampleRate, &inNumSamples, &errCode, &errMsg)) {
    reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND",
           [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioBufferId],
           nil);
    return;
  }
  if (inSampleRate <= 0 || inNumSamples <= 0) {
    reject(@"LANGUAGE_ID_AUDIO_BUFFER_EMPTY",
           [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioBufferId],
           nil);
    return;
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"languageId", instanceId), ^{
    @try {
      int sampleRate = inSampleRate;
      int rangeStart = -1;
      int rangeEnd = -1;
      if (hasStart) {
        const int start = std::max(0, static_cast<int>(std::floor([startSample doubleValue])));
        const int endRaw = std::max(start, static_cast<int>(std::floor([endSample doubleValue])));
        const int end = std::min(endRaw, inNumSamples);
        if (end <= start) {
          resolve(@{
            @"lang": @"",
            @"audioDurationUs": @(0.0),
            @"elapsedMs": @(0.0),
          });
          return;
        }
        rangeStart = start;
        rangeEnd = end;
      }

      PaOfflineSampleView pcmView;
      std::string sliceErrCode;
      std::string sliceErrMsg;
      if (!pa_acquire_offline_sample_view(audioInId, rangeStart, rangeEnd, &pcmView, &sliceErrCode,
                                          &sliceErrMsg) ||
          pcmView.count == 0 || pcmView.data == nullptr) {
        if (!sliceErrCode.empty() && sliceErrCode != "AUDIO_BUFFER_NOT_FOUND") {
          reject([NSString stringWithUTF8String:sliceErrCode.c_str()],
                 sliceErrMsg.empty()
                     ? @"Failed to read offline audio slice"
                     : [NSString stringWithUTF8String:sliceErrMsg.c_str()],
                 nil);
          return;
        }
        reject(@"LANGUAGE_ID_AUDIO_BUFFER_EMPTY",
               [NSString stringWithFormat:@"Offline audio buffer is empty: %@", audioBufferId],
               nil);
        return;
      }
      sampleRate = pcmView.sampleRate;

      const auto t0 = std::chrono::steady_clock::now();
      const int64_t audioDurationUs =
          seg_frames_to_us(static_cast<int64_t>(pcmView.count), sampleRate);

      const auto computed = state->wrapper->compute(
          pcmView.data, static_cast<int32_t>(pcmView.count), sampleRate);
      if (!computed.success) {
        NSString *msg = computed.error.empty()
            ? @"Language identification compute failed"
            : [NSString stringWithUTF8String:computed.error.c_str()];
        SherpaRejectRun(reject,
                        computed.outOfMemory ? @"LANGUAGE_ID_OUT_OF_MEMORY" : @"LANGUAGE_ID_IDENTIFY_FAILED",
                        computed.errorCode, msg, state->wrapper->executionProvider());
        return;
      }

      NSString *langStr = [NSString stringWithUTF8String:computed.lang.c_str()];

      const auto t1 = std::chrono::steady_clock::now();
      const double elapsedMs =
          std::chrono::duration<double, std::milli>(t1 - t0).count();

      resolve(@{
        @"lang": langStr ?: @"",
        @"audioDurationUs": @((double)audioDurationUs),
        @"elapsedMs": @(elapsedMs),
      });
    } @catch (NSException *exception) {
      reject(@"LANGUAGE_ID_IDENTIFY_FAILED",
             [NSString stringWithFormat:@"Language identification failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"LANGUAGE_ID_IDENTIFY_FAILED",
             [NSString stringWithFormat:@"Language identification failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

- (void)destroyLanguageId:(NSString *)instanceId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
  if (instanceId == nil || [instanceId length] == 0) {
    resolve(nil);
    return;
  }
  const std::string instanceIdStr = [instanceId UTF8String];
  dispatch_async(SherpaOnnxInstanceQueue(@"languageId", instanceId), ^{
    sherpaonnx::language_id::bridge::RemoveLanguageId(instanceIdStr);
    resolve(nil);
  });
}

- (void)labelLanguageIdOfflineSegments:(NSString *)instanceId
                             audioInId:(NSString *)audioInId
                          segmentsInId:(NSString *)segmentsInId
                         segmentsOutId:(NSString *)segmentsOutId
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
  if (instanceId == nil || [instanceId length] == 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT", @"instanceId is required", nil);
    return;
  }
  if (audioInId == nil || [audioInId length] == 0) {
    reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND", @"audioInId is required", nil);
    return;
  }
  if (segmentsInId == nil || [segmentsInId length] == 0) {
    reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND", @"segmentsInId is required", nil);
    return;
  }
  if (segmentsOutId == nil || [segmentsOutId length] == 0) {
    reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND", @"segmentsOutId is required", nil);
    return;
  }

  const std::string instanceIdStr = [instanceId UTF8String];
  const std::string audioInIdStr = [audioInId UTF8String];
  const std::string segmentsInIdStr = [segmentsInId UTF8String];
  const std::string segmentsOutIdStr = [segmentsOutId UTF8String];

  if (audioInIdStr.find("off_") != 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline audio buffer (off_*), got: %@", audioInId],
           nil);
    return;
  }
  if (segmentsInIdStr.find("seg_off_") != 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*) for segmentsIn, got: %@", segmentsInId],
           nil);
    return;
  }
  if (segmentsOutIdStr.find("seg_off_") != 0) {
    reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
           [NSString stringWithFormat:@"Expected offline segment buffer (seg_off_*) for segmentsOut, got: %@", segmentsOutId],
           nil);
    return;
  }

  auto state = sherpaonnx::language_id::bridge::LookupLanguageId(instanceIdStr);
  if (!state || !state->isReady()) {
    reject(@"LANGUAGE_ID_NOT_INITIALIZED",
           [NSString stringWithFormat:@"SLID instance not found: %@", instanceId],
           nil);
    return;
  }

  int inSampleRate = 0;
  int inNumSamples = 0;
  std::string errCode;
  std::string errMsg;
  if (!pa_get_offline_metadata(audioInIdStr, &inSampleRate, &inNumSamples, &errCode, &errMsg)) {
    reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND",
           [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioInId],
           nil);
    return;
  }
  if (inSampleRate <= 0 || inNumSamples <= 0) {
    reject(@"LANGUAGE_ID_AUDIO_BUFFER_EMPTY",
           [NSString stringWithFormat:@"Input offline audio buffer is empty: %@", audioInId],
           nil);
    return;
  }

  std::vector<SegRecord> inputSegments;
  {
    std::lock_guard<std::mutex> lock(g_seg_mutex);
    auto itIn = g_seg_offline.find(segmentsInIdStr);
    if (itIn == g_seg_offline.end() || !itIn->second) {
      reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND",
             [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsInId],
             nil);
      return;
    }
    inputSegments = itIn->second->segments;

    auto itOut = g_seg_offline.find(segmentsOutIdStr);
    if (itOut == g_seg_offline.end() || !itOut->second) {
      reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND",
             [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsOutId],
             nil);
      return;
    }
    if (!itOut->second->segments.empty()) {
      reject(@"LANGUAGE_ID_INVALID_ARGUMENT",
             [NSString stringWithFormat:@"segmentsOut must be an empty offline segment buffer: %@", segmentsOutId],
             nil);
      return;
    }
  }

  dispatch_async(SherpaOnnxInstanceQueue(@"languageId", instanceId), ^{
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
          @"dominantLanguage": @"",
          @"distribution": @{},
          @"switches": @[],
          @"segments": @[],
        });
        return;
      }

      std::vector<SegRecord> records;
      records.reserve(speechSpans.size());
      NSMutableArray *segmentsArray = [NSMutableArray arrayWithCapacity:speechSpans.size()];
      NSMutableArray *switchesArray = [NSMutableArray array];
      std::unordered_map<std::string, double> durationByLang;
      double totalSpeechDurationUs = 0.0;
      NSString *previousLang = nil;

      for (size_t i = 0; i < speechSpans.size(); ++i) {
        const auto &span = speechSpans[i];
        const int start = std::max(0, span.startSample);
        const int end = std::min(span.endSample, inNumSamples);
        const int frameCount = std::max(0, end - start);

        PaOfflineSampleView pcmView;
        std::string sliceErrCode;
        std::string sliceErrMsg;
        bool havePcm = false;
        if (frameCount > 0) {
          if (!pa_acquire_offline_sample_view(audioInIdStr, start, end, &pcmView, &sliceErrCode,
                                              &sliceErrMsg)) {
            NSString *code = sliceErrCode.empty()
                ? @"LANGUAGE_ID_IDENTIFY_FAILED"
                : [NSString stringWithUTF8String:sliceErrCode.c_str()];
            NSString *msg = sliceErrMsg.empty()
                ? @"Failed to read offline audio slice"
                : [NSString stringWithUTF8String:sliceErrMsg.c_str()];
            reject(code, msg, nil);
            return;
          }
          havePcm = pcmView.count > 0 && pcmView.data != nullptr;
        }

        NSString *langStr = @"";
        if (havePcm) {
          const auto computed = state->wrapper->compute(
              pcmView.data, static_cast<int32_t>(pcmView.count), inSampleRate);
          if (!computed.success && computed.outOfMemory) {
            // A failed allocation is not an unlabeled segment: reject the whole run.
            reject(@"LANGUAGE_ID_OUT_OF_MEMORY",
                   [NSString stringWithUTF8String:computed.error.c_str()], nil);
            return;
          }
          if (computed.success && !computed.lang.empty()) {
            langStr = [NSString stringWithUTF8String:computed.lang.c_str()];
          }
        }

        const int64_t durationUs = span.durationUs > 0
            ? span.durationUs
            : seg_frames_to_us(static_cast<int64_t>(span.endSample) - span.startSample, inSampleRate);
        const int64_t startUs = seg_frames_to_us(span.startSample, inSampleRate);
        const int64_t endUs = seg_frames_to_us(span.endSample, inSampleRate);

        SegRecord r = span;
        r.payloadJson = std::string("{\"source\":\"languageId\",\"lang\":\"") + [langStr UTF8String] + "\"}";
        records.push_back(std::move(r));

        [segmentsArray addObject:@{
          @"segmentIndex": @(i),
          @"startUs": @((double)startUs),
          @"endUs": @((double)endUs),
          @"durationUs": @((double)durationUs),
          @"lang": langStr,
        }];

        if ([langStr length] > 0) {
          std::string lStr = [langStr UTF8String];
          durationByLang[lStr] += static_cast<double>(durationUs);
          totalSpeechDurationUs += static_cast<double>(durationUs);

          if (previousLang == nil || ![langStr isEqualToString:previousLang]) {
            [switchesArray addObject:@{
              @"atUs": @((double)startUs),
              @"from": previousLang ?: [NSNull null],
              @"to": langStr,
              @"segmentIndex": @(i),
            }];
            previousLang = langStr;
          }
        }
      }

      {
        std::lock_guard<std::mutex> lock(g_seg_mutex);
        auto itOut = g_seg_offline.find(segmentsOutIdStr);
        if (itOut == g_seg_offline.end() || !itOut->second) {
          reject(@"LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND",
                 [NSString stringWithFormat:@"Offline segment buffer not found: %@", segmentsOutId],
                 nil);
          return;
        }
        itOut->second->segments = std::move(records);
      }

      std::string dominantLanguage = "";
      double maxDuration = -1.0;
      NSMutableDictionary *distDict = [NSMutableDictionary dictionary];
      if (totalSpeechDurationUs > 0.0) {
        for (const auto &pair : durationByLang) {
          if (pair.second > maxDuration) {
            maxDuration = pair.second;
            dominantLanguage = pair.first;
          }
          const double fraction = std::round((pair.second / totalSpeechDurationUs) * 10000.0) / 10000.0;
          [distDict setObject:@(fraction) forKey:[NSString stringWithUTF8String:pair.first.c_str()]];
        }
      }

      resolve(@{
        @"labeledCount": @(speechSpans.size()),
        @"dominantLanguage": [NSString stringWithUTF8String:dominantLanguage.c_str()],
        @"distribution": distDict,
        @"switches": switchesArray,
        @"segments": segmentsArray,
      });
    } @catch (NSException *exception) {
      reject(@"LANGUAGE_ID_IDENTIFY_FAILED",
             [NSString stringWithFormat:@"Language identification labeling failed: %@", exception.reason],
             nil);
    } @catch (...) {
      reject(@"LANGUAGE_ID_IDENTIFY_FAILED",
             [NSString stringWithFormat:@"Language identification labeling failed: %@", @"unexpected native error"],
             nil);
    }
  });
}

@end
