#pragma once

#include "../livePipeline/OfflineLivePipelineWorker.h"
#include "PaLiveEntry.h"

#include <memory>
#include <string>
#include <vector>

class SeparationOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  SeparationOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<PaLiveEntry> audioInput,
    std::string audioSegmentInputBufferId,
    std::vector<std::shared_ptr<PaLiveEntry>> audioOutputs,
    std::string separationInstanceId
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return "SEPARATION_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "SEPARATION_FAILED"; }
  void onRelease() override;

protected:
  bool isOutputFinalized() const override {
    for (const auto &out : audioOutputs_) {
      if (isFinished(out)) return true;
    }
    return false;
  }

private:
  std::shared_ptr<PaLiveEntry> audioInput_;
  std::vector<std::shared_ptr<PaLiveEntry>> audioOutputs_;
  std::string separationInstanceId_;
};
