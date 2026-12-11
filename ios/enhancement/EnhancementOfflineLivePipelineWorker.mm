#include "EnhancementOfflineLivePipelineWorker.h"
#include "ort/ProviderError.h"

#include "../enhancement/core/EnhancementBridgeState.h"
#include "sherpa-onnx-enhancement-wrapper.h"

#include <algorithm>
#include <stdexcept>

EnhancementOfflineLivePipelineWorker::EnhancementOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<PaLiveEntry> audioInput,
  std::string audioSegmentInputBufferId,
  std::shared_ptr<PaLiveEntry> audioOutput,
  std::string enhancementInstanceId
) : OfflineLivePipelineWorker(
      std::move(pipelineId),
      std::move(attachedSegmentationEngineId),
      std::move(audioInput),
      std::move(audioSegmentInputBufferId),
      nullptr
    ),
    audioOutput_(std::move(audioOutput)),
    enhancementInstanceId_(std::move(enhancementInstanceId))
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

  sherpaonnx::EnhancedAudioResult result;
  {
    // Lookup only under the feature mutex; the run holds this engine's own lock.
    std::shared_ptr<sherpaonnx::EnhancementWrapper> wrapper;
    std::shared_ptr<std::mutex> engineMutex;
    {
      std::lock_guard<std::mutex> lock(
          sherpaonnx::enhancement::bridge::g_enhancement_mutex);
      auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(
          enhancementInstanceId_);
      if (it == sherpaonnx::enhancement::bridge::g_enhancement_instances.end() ||
          it->second->wrapper == nullptr) {
        throw SoCodedError("ENHANCEMENT_FAILED", "Enhancement instance not found");
      }
      wrapper = it->second->wrapper;
      engineMutex = it->second->engineMutex;
    }
    std::lock_guard<std::mutex> engineLock(*engineMutex);
    result = wrapper->runSamples(
        samples,
        static_cast<int32_t>(speech.sampleRate));
  }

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

void EnhancementOfflineLivePipelineWorker::onRelease() {
  std::lock_guard<std::mutex> lock(
      sherpaonnx::enhancement::bridge::g_enhancement_mutex);
  auto it = sherpaonnx::enhancement::bridge::g_enhancement_instances.find(
      enhancementInstanceId_);
  if (it != sherpaonnx::enhancement::bridge::g_enhancement_instances.end() &&
      it->second->activeLivePipelineId == pipelineId) {
    it->second->activeLivePipelineId.clear();
  }
}
