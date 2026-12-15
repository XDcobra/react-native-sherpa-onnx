#include "SlidOfflineLivePipelineWorker.h"
#include "ort/ProviderError.h"

#include "SegmentRegistry.h"
#include "TextRegistry.h"
#include "TxtMetaBridge.h"

#include <algorithm>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr int kMinDurationMs = 1500;

std::string BuildLanguageIdPayloadJson(const std::string &lang) {
  std::string escaped;
  escaped.reserve(lang.size());
  for (char c : lang) {
    if (c == '\\' || c == '"') {
      escaped.push_back('\\');
    }
    escaped.push_back(c);
  }
  return std::string("{\"source\":\"languageId\",\"lang\":\"") + escaped + "\"}";
}

}  // namespace

SlidOfflineLivePipelineWorker::SlidOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<PaLiveEntry> audioInput,
  std::string audioSegmentInputBufferId,
  std::string audioInBufferId,
  std::shared_ptr<TxtLiveEntry> textOutput,
  std::string targetSegmentsOutBufferId,
  sherpaonnx::SoEngineLease<sherpaonnx::SpokenLanguageIdWrapper> engine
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
    engine_(std::move(engine))
{
  setLiveOutputs(SoLiveOutputs(StartCodesId::LanguageId)
                     .add(SoInputKind::Text, textOutput_ ? textOutput_->bufferId : std::string())
                     .add(SoInputKind::Segment, targetSegmentsOutBufferId_));
}

void SlidOfflineLivePipelineWorker::onSegmentCommitted(
  const CommittedSegmentRef &segment
) {
  if (!std::holds_alternative<CommittedSegmentSpeech>(segment)) return;
  if (!audioInput() || !textOutput_ || !engine_) {
    throw std::runtime_error("Invalid SLID live pipeline worker state");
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

  const auto computed =
      engine_->compute(samples, speech.sampleRate);
  if (!computed.success && computed.outOfMemory) {
    throw SoCodedError("LANGUAGE_ID_OUT_OF_MEMORY", computed.error);
  }
  // A run that failed off cpu stops the pipeline (OfflineLivePipelineWorker::recordFailure, as
  // on Android); other failures stay skipped.
  if (!computed.success && sherpa_onnx::IsProviderFailureMessage(
                               sherpa_onnx::RunErrorText(computed.errorCode, computed.error))) {
    throw std::runtime_error(sherpa_onnx::RunErrorText(computed.errorCode, computed.error));
  }
  const std::string lang = computed.success ? computed.lang : "";
  if (lang.empty()) return;

  const int64_t startUs = seg_frames_to_us(speech.startSample, speech.sampleRate);
  const int64_t endUs = seg_frames_to_us(speech.endSample, speech.sampleRate);

  std::vector<std::string> tokens;
  // The span as two token times: [startUs, endUs].
  std::vector<int64_t> timestamps = { startUs, endUs };
  std::string err;
  NSDictionary *meta = @{ @"durationUs": @((double)durationUs) };
  if (!txt_live_commit_segment(
        textOutput_,
        lang,
        tokens,
        timestamps,
        "language_id",
        txtMetaJsonFromDict(meta),
        &err
      )) {
    throw SoOutputWriteError(
      err.empty() ? "Failed to commit SLID text segment" : err
    );
  }
  addUnitsWritten(static_cast<int64_t>(lang.size()));

  if (targetSegmentsOutBufferId_.empty()) return;

  const std::string payloadJson = BuildLanguageIdPayloadJson(lang);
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
      appendError.empty() ? "Failed to append SLID labeled segment" : appendError
    );
  }
}

void SlidOfflineLivePipelineWorker::onRunEnded() {
  engine_.reset();
}
