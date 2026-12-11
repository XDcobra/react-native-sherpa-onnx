#pragma once

#include "../livePipeline/OfflineLivePipelineWorker.h"
#include "PaLiveEntry.h"

#include <memory>
#include <string>

class EnhancementOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  EnhancementOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<PaLiveEntry> audioInput,
    std::string audioSegmentInputBufferId,
    std::shared_ptr<PaLiveEntry> audioOutput,
    std::string enhancementInstanceId
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return "ENHANCEMENT_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "ENHANCEMENT_FAILED"; }
  void onRelease() override;

protected:
  bool isOutputFinalized() const override { return isFinished(audioOutput_); }

private:
  std::shared_ptr<PaLiveEntry> audioInput_;
  std::shared_ptr<PaLiveEntry> audioOutput_;
  std::string enhancementInstanceId_;
};
