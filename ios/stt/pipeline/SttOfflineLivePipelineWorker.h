#pragma once

#include "../../livePipeline/OfflineLivePipelineWorker.h"
#include "sherpa-onnx-stt-engine-wrapper.h"

#include <memory>

class SttOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  SttOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<PaLiveEntry> audioInput,
    std::string audioSegmentInputBufferId,
    std::shared_ptr<TxtLiveEntry> textOutput,
    std::shared_ptr<sherpaonnx::SttWrapper> wrapper
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return "STT_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "STT_TRANSCRIBE_FAILED"; }

protected:
  bool isOutputFinalized() const override { return isFinished(textOutput_); }

private:
  std::shared_ptr<PaLiveEntry> audioInput_;
  std::shared_ptr<TxtLiveEntry> textOutput_;
  std::shared_ptr<sherpaonnx::SttWrapper> wrapper_;
};
