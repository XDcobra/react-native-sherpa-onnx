#pragma once

#include "../../livePipeline/OfflineLivePipelineWorker.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-punct-engine-wrapper.h"

#include <memory>

class PunctuationOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  PunctuationOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<TxtLiveEntry> textInput,
    std::string textSegmentInputBufferId,
    std::shared_ptr<TxtLiveEntry> textOutput,
    /** The engine, leased from the registry for the whole run: a re-init or destroy of the id stops the pipeline and waits for it. */
    sherpaonnx::SoEngineLease<sherpaonnx::OfflinePunctuationWrapper> engine,
    std::string textInputNormalization
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  /** The lease ends with the run, so a re-init or destroy waiting for it goes on. */
  void onRunEnded() override;
  std::string outOfMemoryCode() const override { return "PUNCTUATION_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "PUNCTUATION_FAILED"; }

protected:
private:
  std::shared_ptr<TxtLiveEntry> textOutput_;
  sherpaonnx::SoEngineLease<sherpaonnx::OfflinePunctuationWrapper> engine_;
  std::string textInputNormalization_;
};
