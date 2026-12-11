#include "AudioTaggingOfflineLivePipelineWorker.h"
#include "ort/ProviderError.h"

#import <Foundation/Foundation.h>

#include "SegmentRegistry.h"
#include "TextRegistry.h"
#include "TxtMetaBridge.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr int kMinDurationMs = 1500;

std::string EscapeJsonString(const std::string &value) {
  std::string escaped;
  escaped.reserve(value.size());
  for (char c : value) {
    if (c == '\\' || c == '"') {
      escaped.push_back('\\');
    }
    escaped.push_back(c);
  }
  return escaped;
}

std::string BuildAudioTaggingPayloadJson(
  const std::string &primaryName,
  const NSArray *events
) {
  NSMutableArray *eventMaps = [NSMutableArray array];
  if (events != nil) {
    for (id item in events) {
      if (![item isKindOfClass:[NSDictionary class]]) continue;
      NSDictionary *ev = (NSDictionary *)item;
      NSString *name = [ev[@"name"] isKindOfClass:[NSString class]] ? ev[@"name"] : @"";
      NSNumber *index = [ev[@"index"] isKindOfClass:[NSNumber class]] ? ev[@"index"] : @(-1);
      NSNumber *prob = [ev[@"prob"] isKindOfClass:[NSNumber class]] ? ev[@"prob"] : @(0.0);
      [eventMaps addObject:@{
        @"name": name ?: @"",
        @"index": index,
        @"prob": prob,
      }];
    }
  }

  NSError *error = nil;
  NSData *jsonData = [NSJSONSerialization dataWithJSONObject:@{
    @"source": @"audioTagging",
    @"primaryName": [NSString stringWithUTF8String:primaryName.c_str()] ?: @"",
    @"events": eventMaps,
  } options:0 error:&error];
  if (jsonData == nil) {
    return std::string("{\"source\":\"audioTagging\",\"primaryName\":\"") +
           EscapeJsonString(primaryName) + "\",\"events\":[]}";
  }
  NSString *json = [[NSString alloc] initWithData:jsonData encoding:NSUTF8StringEncoding];
  return json != nil ? std::string([json UTF8String]) : "{}";
}

}  // namespace

AudioTaggingOfflineLivePipelineWorker::AudioTaggingOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<PaLiveEntry> audioInput,
  std::string audioSegmentInputBufferId,
  std::string audioInBufferId,
  std::shared_ptr<TxtLiveEntry> textOutput,
  std::string targetSegmentsOutBufferId,
  std::shared_ptr<sherpaonnx::audio_tagging::bridge::AudioTaggingInstanceState> taggingState,
  int32_t topK
)
  : OfflineLivePipelineWorker(
      std::move(pipelineId),
      std::move(attachedSegmentationEngineId),
      std::move(audioInput),
      std::move(audioSegmentInputBufferId),
      nullptr
    ),
    audioInBufferId_(std::move(audioInBufferId)),
    textOutput_(std::move(textOutput)),
    targetSegmentsOutBufferId_(std::move(targetSegmentsOutBufferId)),
    taggingState_(std::move(taggingState)),
    topK_(std::max<int32_t>(1, topK))
{
  setLiveOutputs(SoLiveOutputs(StartCodesId::AudioTagging)
                     .add(SoInputKind::Text, textOutput_ ? textOutput_->bufferId : std::string())
                     .add(SoInputKind::Segment, targetSegmentsOutBufferId_));
}

void AudioTaggingOfflineLivePipelineWorker::onSegmentCommitted(
  const CommittedSegmentRef &segment
) {
  if (!std::holds_alternative<CommittedSegmentSpeech>(segment)) return;
  if (!audioInput() || !textOutput_ || !taggingState_ || !taggingState_->isReady()) {
    throw std::runtime_error("Invalid audio tagging live pipeline worker state");
  }

  const auto &speech = std::get<CommittedSegmentSpeech>(segment);
  const int frameCount = std::max(0, speech.endSample - speech.startSample);
  if (frameCount <= 0) return;

  const int64_t durationUs = speech.durationUs > 0
      ? speech.durationUs
      : seg_frames_to_us(frameCount, speech.sampleRate);
  if (durationUs < static_cast<int64_t>(kMinDurationMs) * 1000) {
    return;
  }

  auto samples = audioInput()->getSamplesSlice(speech.startSample, frameCount);
  if (samples.empty()) return;

  const auto computed = taggingState_->wrapper->compute(
      samples, speech.sampleRate, std::optional<int32_t>(topK_));
  if (!computed.success && computed.outOfMemory) {
    throw std::runtime_error("AUDIO_TAGGING_OUT_OF_MEMORY: " + computed.error);
  }
  if (!computed.success) {
    throw std::runtime_error(sherpa_onnx::RunErrorText(
      computed.errorCode,
      computed.error.empty() ? "Audio tagging live compute failed" : computed.error));
  }

  NSMutableArray *events = [NSMutableArray arrayWithCapacity:computed.events.size()];
  std::string primaryName;
  for (const auto &ev : computed.events) {
    NSString *name = [NSString stringWithUTF8String:ev.name.c_str()] ?: @"";
    [events addObject:@{
      @"name": name,
      @"index": @(ev.index),
      @"prob": @(ev.prob),
    }];
    if (primaryName.empty() && [name length] > 0) {
      primaryName = [name UTF8String];
    }
  }

  if (primaryName.empty() || events.count == 0) return;

  const int64_t startUs = seg_frames_to_us(speech.startSample, speech.sampleRate);
  const int64_t endUs = seg_frames_to_us(speech.endSample, speech.sampleRate);

  // LiveText meta is a Fabric-safe JSON tree (nested events array).
  NSDictionary *meta = @{
    @"durationUs": @((double)durationUs),
    @"events": events,
  };

  std::vector<std::string> tokens;
  // The span as two token times: [startUs, endUs].
  std::vector<int64_t> timestamps = { startUs, endUs };
  std::string err;
  if (!txt_live_commit_segment(
        textOutput_,
        primaryName,
        tokens,
        timestamps,
        "audio_tagging",
        txtMetaJsonFromDict(meta),
        &err
      )) {
    throw SoOutputWriteError(
      err.empty() ? "Failed to commit audio tagging text segment" : err
    );
  }
  addUnitsWritten(static_cast<int64_t>(primaryName.size()));

  if (targetSegmentsOutBufferId_.empty()) return;

  const std::string payloadJson = BuildAudioTaggingPayloadJson(primaryName, events);
  const std::string sourceAudioBufferId =
      speech.sourceAudioBufferId.empty() ? audioInBufferId_ : speech.sourceAudioBufferId;

  std::string segmentId;
  int segmentIndex = -1;
  std::string appendError;
  const bool ok = seg_live_append_segment(
    targetSegmentsOutBufferId_,
    "speech",
    sourceAudioBufferId,
    speech.startSample,
    speech.endSample,
    speech.sampleRate,
    durationUs,
    speech.hasConfidence,
    speech.confidence,
    payloadJson,
    &segmentId,
    &segmentIndex,
    &appendError
  );
  if (!ok) {
    throw SoOutputWriteError(
      appendError.empty() ? "Failed to append audio tagging labeled segment" : appendError
    );
  }
}
