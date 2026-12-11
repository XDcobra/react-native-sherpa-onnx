#include "TtsOfflineLivePipelineWorker.h"
#include "ort/ProviderError.h"

#include <stdexcept>
#include <vector>

TtsOfflineLivePipelineWorker::TtsOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<TxtLiveEntry> textInput,
  std::shared_ptr<PaLiveEntry> audioOutput,
  std::shared_ptr<sherpaonnx::TtsWrapper> wrapper,
  int32_t defaultSid,
  float defaultSpeed,
  std::optional<sherpaonnx::VoiceCloneOptions> voiceClone,
  std::optional<std::string> defaultLang,
  std::optional<int32_t> defaultNumSteps,
  std::vector<std::vector<int32_t>> defaultPhonemeCodepoints,
  std::vector<std::vector<std::string>> defaultTokens
)
  : OfflineLivePipelineWorker(
      std::move(pipelineId),
      std::move(attachedSegmentationEngineId),
      nullptr,
      "",
      textInput
    ),
    audioOutput_(std::move(audioOutput)),
    wrapper_(std::move(wrapper)),
    defaultSid_(defaultSid),
    defaultSpeed_(defaultSpeed),
    voiceClone_(std::move(voiceClone)),
    defaultLang_(std::move(defaultLang)),
    defaultNumSteps_(std::move(defaultNumSteps)),
    defaultPhonemeCodepoints_(std::move(defaultPhonemeCodepoints)),
    defaultTokens_(std::move(defaultTokens))
{
  setLiveOutputs(SoLiveOutputs(StartCodesId::Tts)
                     .add(SoInputKind::Audio, audioOutput_ ? audioOutput_->bufferId : std::string()));
}

void TtsOfflineLivePipelineWorker::onSegmentCommitted(
  const CommittedSegmentRef &segment
) {
  if (!std::holds_alternative<CommittedSegmentText>(segment)) return;
  if (!audioOutput_ || !wrapper_) {
    throw std::runtime_error("Invalid offline live TTS worker state");
  }

  // A stopped pipeline does not start the committed spans that are still queued.
  if (isStopRequested()) return;

  const auto &textSeg = std::get<CommittedSegmentText>(segment);
  const bool hasPhonemes =
    !defaultPhonemeCodepoints_.empty() ||
    !defaultTokens_.empty() ||
    (voiceClone_.has_value() &&
     (!voiceClone_->phoneme_codepoints.empty() || !voiceClone_->tokens.empty()));
  // Blank (empty or whitespace-only) text without phonemes is skipped, not an error.
  const bool blankText = textSeg.text.find_first_not_of(" \t\n\r\f\v") == std::string::npos;
  if (blankText && !hasPhonemes) return;

  int32_t effectiveSid = defaultSid_;
  float effectiveSpeed = defaultSpeed_;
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

  std::optional<sherpaonnx::VoiceCloneOptions> genOpt = voiceClone_;
  if (!genOpt.has_value()) {
    sherpaonnx::VoiceCloneOptions nonClone;
    bool any = false;
    if (defaultLang_.has_value() && !defaultLang_->empty()) {
      nonClone.extra["lang"] = *defaultLang_;
      any = true;
    }
    if (defaultNumSteps_.has_value()) {
      nonClone.apply_num_steps = true;
      nonClone.num_steps = *defaultNumSteps_;
      any = true;
    }
    if (!defaultPhonemeCodepoints_.empty()) {
      nonClone.phoneme_codepoints = defaultPhonemeCodepoints_;
      any = true;
    }
    if (!defaultTokens_.empty()) {
      nonClone.tokens = defaultTokens_;
      any = true;
    }
    if (any) {
      genOpt = std::move(nonClone);
    }
  } else {
    if (genOpt->phoneme_codepoints.empty()) {
      genOpt->phoneme_codepoints = defaultPhonemeCodepoints_;
    }
    if (genOpt->tokens.empty()) {
      genOpt->tokens = defaultTokens_;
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
  const bool ok = wrapper_->generateStream(
    textSeg.text,
    effectiveSid,
    effectiveSpeed,
    streamCb,
    genOpt,
    &audio
  );
  // A run that ended because of a stop reports no audio and no error.
  if (isStopRequested()) return;
  if (ok && audio.samples.empty() && !collected.empty()) {
    audio.samples = std::move(collected);
    audio.sampleRate = wrapper_->getSampleRate();
  }
  if (audio.samples.empty() || audio.sampleRate <= 0) {
    // A failed generate is reported with its code (TTS_OUT_OF_MEMORY stops the pipeline;
    // off cpu TTS_PROVIDER_FAILED, with the provider in the text); an empty-output result
    // stays silent.
    if (!audio.errorCode.empty() && audio.errorCode != "TTS_EMPTY_OUTPUT") {
      throw std::runtime_error(audio.errorCode + ": " + audio.errorMessage);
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
