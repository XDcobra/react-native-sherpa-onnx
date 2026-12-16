#include "EnhancementPipelineWorker.h"
#include "ort/ProviderError.h"
#include <algorithm>
#include <chrono>

EnhancementPipelineWorker::EnhancementPipelineWorker(
  sherpaonnx::SoEngineLease<sherpaonnx::OnlineEnhancementWrapper> wrapper,
  std::shared_ptr<PaLiveEntry> inputEntry,
  int inputCursorId,
  std::shared_ptr<PaLiveEntry> outputEntry
)
  : SoAudioStreamingWorker({"ENHANCEMENT_OUT_OF_MEMORY", "ENHANCEMENT_FAILED",
                            "Unknown error in enhancement pipeline", "ENHANCEMENT_FAILED"},
                           std::move(inputEntry), 0),
    wrapper_(std::move(wrapper)),
    outputEntry_(std::move(outputEntry))
{
  outputs_ = SoLiveOutputs(StartCodesId::Enhancement)
                 .add(SoInputKind::Audio, outputEntry_ ? outputEntry_->bufferId : std::string());
  pipelineId = std::string("enhancement_") +
    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  cursorId_ = inputCursorId;
}

void EnhancementPipelineWorker::prepare() {
  chunkSize_ = wrapper_->getFrameShiftInSamples();
  sampleRate_ = wrapper_->getSampleRate();
}

void EnhancementPipelineWorker::processChunk(const std::vector<float> &chunk) {
  auto denoised = wrapper_->runSamples(chunk, sampleRate_);
  if (!denoised.error.empty())
    throw std::runtime_error(sherpa_onnx::RunErrorText(denoised.errorCode, denoised.error));
  auto appendResult = outputEntry_->tryAppendSamples(
    denoised.samples.data(),
    denoised.samples.size(),
    sampleRate_,
    PaLiveAppendOrigin::pipeline(PaLivePipelineWriter::Enhancement)
  );
  if (appendResult == PaLiveEntry::AppendResult::BUFFER_FINALIZED) {
    endOnRefusedOutput();
    return;
  }
  count(1, chunk.size(), denoised.samples.size());
}

void EnhancementPipelineWorker::flushEngine(bool endOfAudio) {
  auto flushed = wrapper_->flush();
  if (!flushed.error.empty())
    throw std::runtime_error(sherpa_onnx::RunErrorText(flushed.errorCode, flushed.error));
  if (flushed.samples.empty()) return;
  auto appendResult = outputEntry_->tryAppendSamples(
    flushed.samples.data(),
    flushed.samples.size(),
    endOfAudio ? sampleRate_ : wrapper_->getSampleRate(),
    PaLiveAppendOrigin::pipeline(PaLivePipelineWriter::Enhancement)
  );
  if (appendResult == PaLiveEntry::AppendResult::APPENDED) {
    count(0, 0, flushed.samples.size());
  } else {
    endOnRefusedOutput();
  }
}

// Enhancement reports a refused append by return value, including on a control flush.
void EnhancementPipelineWorker::endOnRefusedOutput() {
  bool finalized = false;
  const SoError gone = outputs_.look(&finalized);
  {
    std::lock_guard<std::mutex> lock(statusMutex_);
    if (gone) so_set_output_gone_failure(gone, &status_.error, &status_.errorCode, &status_.errorBuffer);
    else status_.outputFinalized = true;
  }
  stop();
}
