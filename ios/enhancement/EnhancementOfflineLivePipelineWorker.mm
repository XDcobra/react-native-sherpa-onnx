#include "EnhancementOfflineLivePipelineWorker.h"
#include "ort/ProviderError.h"

#include "sherpa-onnx-enhancement-wrapper.h"

#include <algorithm>
#include <stdexcept>

EnhancementOfflineLivePipelineWorker::EnhancementOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<PaLiveEntry> audioInput,
  std::string audioSegmentInputBufferId,
  std::shared_ptr<PaLiveEntry> audioOutput,
  sherpaonnx::SoEngineLease<sherpaonnx::EnhancementWrapper> engine
) : OfflineLivePipelineWorker(
      std::move(pipelineId),
      std::move(attachedSegmentationEngineId),
      std::move(audioInput),
      std::move(audioSegmentInputBufferId),
      nullptr
    ),
    audioOutput_(std::move(audioOutput)),
    engine_(std::move(engine))
{
  setLiveOutputs(SoLiveOutputs(StartCodesId::Enhancement)
                     .add(SoInputKind::Audio, audioOutput_ ? audioOutput_->bufferId : std::string()));
}

void EnhancementOfflineLivePipelineWorker::onSegmentCommitted(const CommittedSegmentRef &segment) {
  if (!std::holds_alternative<CommittedSegmentSpeech>(segment)) {
    throw std::runtime_error("Expected speech segment in enhancement live overload");
  }

  const auto &speech = std::get<CommittedSegmentSpeech>(segment);

  if (audioOutput_->sampleRate != speech.sampleRate) {
    throw std::runtime_error(
      "ENHANCEMENT_SAMPLE_RATE_MISMATCH: live audio out is " + std::to_string(audioOutput_->sampleRate) +
      " Hz; chunk is " + std::to_string(speech.sampleRate) + " Hz"
    );
  }

  const int frameCount = std::max(0, speech.endSample - speech.startSample);
  if (frameCount <= 0) return;

  auto samples = audioInput()->getSamplesSlice(speech.startSample, frameCount);
  if (samples.empty()) return;

  if (!engine_) {
    throw std::runtime_error("Invalid enhancement live pipeline worker state");
  }
  // The engine is leased for the whole run (the wrapper serializes its runs).
  const sherpaonnx::EnhancedAudioResult result =
      engine_->runSamples(samples, static_cast<int32_t>(speech.sampleRate));

  if (!result.error.empty()) {
    if (result.outOfMemory) {
      throw SoCodedError("ENHANCEMENT_OUT_OF_MEMORY", result.error);
    }
    // Off cpu: ENHANCEMENT_PROVIDER_FAILED (the wrapper names it).
    if (result.errorCode.empty()) throw SoCodedError("ENHANCEMENT_FAILED", result.error);
    throw std::runtime_error(sherpa_onnx::RunErrorText(result.errorCode, result.error));
  }
  if (result.samples.empty()) return;

  const auto appendResult = audioOutput_->tryAppendSamples(
    result.samples.data(),
    result.samples.size(),
    result.sampleRate,
    PaLiveAppendOrigin::pipeline(PaLivePipelineWriter::Enhancement)
  );
  // A refused append: a released output fails the pipeline, a finalized one ends it normally
  // (the same as TTS and separation, and as Android).
  if (appendResult != PaLiveEntry::AppendResult::APPENDED) {
    endOnRefusedOutput();
    return;
  }

  addUnitsWritten(static_cast<int64_t>(result.samples.size()));
}

void EnhancementOfflineLivePipelineWorker::onRunEnded() {
  engine_.reset();
}
