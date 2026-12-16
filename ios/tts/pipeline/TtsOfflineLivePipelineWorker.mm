#include "TtsOfflineLivePipelineWorker.h"
#include "ort/ProviderError.h"
#include "tts/TtsResultJsValue.h"

#include <stdexcept>
#include <vector>

TtsOfflineLivePipelineWorker::TtsOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<TxtLiveEntry> textInput,
  std::shared_ptr<PaLiveEntry> audioOutput,
  TtsLease engine,
  sherpaonnx::TtsGenerationOptions generation,
  std::optional<sherpaonnx::VoiceCloneOptions> cloning
)
  : OfflineLivePipelineWorker(
      std::move(pipelineId),
      std::move(attachedSegmentationEngineId),
      nullptr,
      "",
      textInput
    ),
    audioOutput_(std::move(audioOutput)),
    engine_(std::move(engine)),
    generation_(std::move(generation)),
    cloning_(std::move(cloning))
{
  setLiveOutputs(SoLiveOutputs(StartCodesId::Tts)
                     .add(SoInputKind::Audio, audioOutput_ ? audioOutput_->bufferId : std::string()));
}

void TtsOfflineLivePipelineWorker::onRunEnded() {
  engine_.reset();
}

void TtsOfflineLivePipelineWorker::onSegmentCommitted(
  const CommittedSegmentRef &segment
) {
  if (!std::holds_alternative<CommittedSegmentText>(segment)) return;
  if (!audioOutput_ || !engine_) {
    throw std::runtime_error("Invalid offline live TTS worker state");
  }

  // A stopped pipeline does not start the committed spans that are still queued.
  if (isStopRequested()) return;

  const auto &textSeg = std::get<CommittedSegmentText>(segment);
  // Blank (empty or whitespace-only) text without phonemes is skipped, not an error.
  const bool blankText = textSeg.text.find_first_not_of(" \t\n\r\f\v") == std::string::npos;
  if (blankText && !generation_.hasPhonemeInput()) return;

  // The options of the start; the sid and speed of the segment win.
  int32_t effectiveSid = generation_.sid;
  float effectiveSpeed = generation_.speed;
  if (textSeg.meta != nil) {
    NSNumber *sidVal = textSeg.meta[@"sid"];
    if ([sidVal isKindOfClass:[NSNumber class]]) {
      effectiveSid = [sidVal intValue];
    }
    NSNumber *spdVal = textSeg.meta[@"speed"];
    if ([spdVal isKindOfClass:[NSNumber class]]) {
      effectiveSpeed = [spdVal floatValue];
    }
  }

  // The callback returns 0 once stop/release was requested: the model ends after the current
  // sentence (after the current flow-matching step for ZipVoice). Flush and reset never
  // cancel a segment. The callback runs on this thread inside generateStream, and release()
  // joins this thread before the worker is destroyed, so `this` outlives every call.
  std::vector<float> collected;
  auto streamCb = [this, &collected](const float *chunk, int32_t n, float /*progress*/) -> int32_t {
    if (chunk != nullptr && n > 0) {
      collected.insert(collected.end(), chunk, chunk + n);
    }
    return isStopRequested() ? 0 : 1;
  };
  sherpaonnx::TtsWrapper::AudioResult audio;
  audio.sampleRate = 0;
  const bool ok = engine_->generateStream(
    textSeg.text,
    effectiveSid,
    effectiveSpeed,
    streamCb,
    cloning_,
    &audio
  );
  // A run that ended because of a stop reports no audio and no error.
  if (isStopRequested()) return;
  if (ok && audio.samples.empty() && !collected.empty()) {
    audio.samples = std::move(collected);
    audio.sampleRate = engine_->getSampleRate();
  }
  if (!sherpaonnx::HasGeneratedAudio(audio)) {
    // A failed generate is reported with its code (TTS_OUT_OF_MEMORY stops the pipeline;
    // off cpu TTS_PROVIDER_FAILED, with the provider in the text); an empty-output result
    // stays silent.
    const auto failure = sherpaonnx::TtsGenerationFailure(audio);
    if (failure.code != sherpaonnx::kTtsErrorEmptyOutput) {
      throw SoCodedError(failure.code, failure.message);
    }
    return;
  }

  auto appendResult = audioOutput_->tryAppendSamples(
    audio.samples.data(),
    audio.samples.size(),
    audio.sampleRate,
    PaLiveAppendOrigin::pipeline(PaLivePipelineWriter::Tts)
  );
  if (appendResult == PaLiveEntry::AppendResult::BUFFER_FINALIZED) {
    endOnRefusedOutput();
    return;
  }
  if (appendResult != PaLiveEntry::AppendResult::APPENDED) return;
  addUnitsWritten(static_cast<int64_t>(audio.samples.size()));
}
