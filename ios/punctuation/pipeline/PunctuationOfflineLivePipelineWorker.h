#pragma once

#include "../../livePipeline/OfflineLivePipelineWorker.h"

class PunctuationOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  PunctuationOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<TxtLiveEntry> textInput,
    std::string textSegmentInputBufferId,
    std::shared_ptr<TxtLiveEntry> textOutput,
    std::string punctuationInstanceId,
    std::string textInputNormalization
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return "PUNCTUATION_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "PUNCTUATION_FAILED"; }

protected:
  bool isOutputFinalized() const override { return isFinished(textOutput_); }

private:
  std::shared_ptr<TxtLiveEntry> textOutput_;
  std::string punctuationInstanceId_;
  std::string textInputNormalization_;
};
