#pragma once

#include "../../livePipeline/OfflineLivePipelineWorker.h"
#include "init/SoEngineRegistry.h"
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
    /** The engine, leased from the registry for the whole run: a re-init or destroy of the id stops the pipeline and waits for it. */
    sherpaonnx::SoEngineLease<sherpaonnx::SttWrapper> engine
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  /** The lease ends with the run, so a re-init or destroy waiting for it goes on. */
  void onRunEnded() override;
  std::string outOfMemoryCode() const override { return "STT_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "STT_TRANSCRIBE_FAILED"; }

protected:
private:
  std::shared_ptr<TxtLiveEntry> textOutput_;
  sherpaonnx::SoEngineLease<sherpaonnx::SttWrapper> engine_;
};
