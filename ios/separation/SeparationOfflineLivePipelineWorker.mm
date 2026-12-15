#include "SeparationOfflineLivePipelineWorker.h"
#include "ort/ProviderError.h"

#include "sherpa-onnx-separation-wrapper.h"

#include <algorithm>
#include <new>
#include <stdexcept>

SeparationOfflineLivePipelineWorker::SeparationOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<PaLiveEntry> audioInput,
  std::string audioSegmentInputBufferId,
  std::vector<std::shared_ptr<PaLiveEntry>> audioOutputs,
  sherpaonnx::SoEngineLease<sherpaonnx::SeparationWrapper> engine
) : OfflineLivePipelineWorker(
      std::move(pipelineId),
      std::move(attachedSegmentationEngineId),
      std::move(audioInput),
      std::move(audioSegmentInputBufferId),
      nullptr
    ),
    audioOutputs_(std::move(audioOutputs)),
    engine_(std::move(engine))
{
  SoLiveOutputs outputs(StartCodesId::Separation);
  for (const auto &out : audioOutputs_) {
    if (out) outputs.add(SoInputKind::Audio, out->bufferId);
  }
  setLiveOutputs(std::move(outputs));
}

void SeparationOfflineLivePipelineWorker::onSegmentCommitted(const CommittedSegmentRef &segment) {
  if (!std::holds_alternative<CommittedSegmentSpeech>(segment)) {
    throw std::runtime_error("Expected speech segment in separation live overload");
  }

  const auto &speech = std::get<CommittedSegmentSpeech>(segment);

  const int frameCount = std::max(0, speech.endSample - speech.startSample);
  if (frameCount <= 0) return;

  std::vector<float> samples;
  sherpaonnx::SeparationProcessResult processResult;
  try {
    samples = audioInput()->getSamplesSlice(speech.startSample, frameCount);
    if (samples.empty()) return;

    if (!engine_) {
      throw std::runtime_error("Invalid separation live pipeline worker state");
    }
    // The engine is leased for the whole run (the wrapper serializes its runs).
    processResult = engine_->processMonoSamples(samples, static_cast<int32_t>(speech.sampleRate));
  } catch (const std::bad_alloc &) {
    throw SoCodedError("SEPARATION_OUT_OF_MEMORY",
                       "Not enough memory for offline source separation");
  }

  if (!processResult.success && processResult.outOfMemory) {
    throw SoCodedError("SEPARATION_OUT_OF_MEMORY", processResult.error);
  }
  if (!processResult.success) {
    const std::string msg = processResult.error.empty()
      ? "Failed to separate audio chunk"
      : processResult.error;
    throw std::runtime_error(sherpa_onnx::RunErrorText(processResult.errorCode, msg));
  }

  if (processResult.stems.size() != audioOutputs_.size()) {
    throw SoCodedError("SEPARATION_FAILED", "native separation stem count mismatch");
  }

  int64_t stem0SamplesWritten = 0;
  for (size_t i = 0; i < processResult.stems.size(); ++i) {
    const auto &stem = processResult.stems[i];
    if (stem.samples.empty()) continue;

    auto &audioOutput = audioOutputs_[i];
    if (audioOutput->sampleRate != speech.sampleRate) {
      throw SoCodedError(
        "SEPARATION_SAMPLE_RATE_MISMATCH", "live audio out[" + std::to_string(i) + "] is " +
        std::to_string(audioOutput->sampleRate) + " Hz; chunk is " +
        std::to_string(speech.sampleRate) + " Hz"
      );
    }

    auto appendResult = audioOutput->tryAppendSamples(
      stem.samples.data(),
      stem.samples.size(),
      stem.sampleRate,
      PaLiveAppendOrigin::pipeline(PaLivePipelineWriter::Separation)
    );
    if (appendResult == PaLiveEntry::AppendResult::BUFFER_FINALIZED) {
      endOnRefusedOutput();
      return;
    }
    if (appendResult == PaLiveEntry::AppendResult::APPENDED && i == 0) {
      stem0SamplesWritten = static_cast<int64_t>(stem.samples.size());
    }
  }

  if (stem0SamplesWritten > 0) {
    addUnitsWritten(stem0SamplesWritten);
  }
}

void SeparationOfflineLivePipelineWorker::onRunEnded() {
  engine_.reset();
}
