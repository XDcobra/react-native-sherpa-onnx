#include "SttOfflineLivePipelineWorker.h"

#include "TxtMetaBridge.h"
#include <algorithm>
#include <stdexcept>

SttOfflineLivePipelineWorker::SttOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<PaLiveEntry> audioInput,
  std::string audioSegmentInputBufferId,
  std::shared_ptr<TxtLiveEntry> textOutput,
  sherpaonnx::SoEngineLease<sherpaonnx::SttWrapper> engine
)
  : OfflineLivePipelineWorker(
      std::move(pipelineId),
      std::move(attachedSegmentationEngineId),
      std::move(audioInput),
      std::move(audioSegmentInputBufferId),
      nullptr
    ),
    textOutput_(std::move(textOutput)),
    engine_(std::move(engine))
{
  setLiveOutputs(SoLiveOutputs(StartCodesId::Stt)
                     .add(SoInputKind::Text, textOutput_ ? textOutput_->bufferId : std::string()));
}

void SttOfflineLivePipelineWorker::onRunEnded() {
  engine_.reset();
}

void SttOfflineLivePipelineWorker::onSegmentCommitted(
  const CommittedSegmentRef &segment
) {
  if (!std::holds_alternative<CommittedSegmentSpeech>(segment)) return;
  if (!audioInput() || !textOutput_ || !engine_) {
    throw std::runtime_error("Invalid STT live pipeline worker state");
  }

  const auto &speech = std::get<CommittedSegmentSpeech>(segment);
  const int frameCount = std::max(0, speech.endSample - speech.startSample);
  if (frameCount <= 0) return;

  auto samples = audioInput()->getSamplesSlice(speech.startSample, frameCount);
  if (samples.empty()) return;

  auto result = engine_->transcribeSamples(
    samples,
    static_cast<int32_t>(speech.sampleRate)
  );

  std::string err;
  if (!txt_live_commit_segment(
        textOutput_,
        result.text,
        result.tokens,
        result.timestampsUs,
        "segmentation_engine",
        std::string{},
        &err
      )) {
    throw SoOutputWriteError(
      err.empty() ? "Failed to commit STT text segment" : err
    );
  }

  addUnitsWritten(static_cast<int64_t>(result.text.size()));
}
