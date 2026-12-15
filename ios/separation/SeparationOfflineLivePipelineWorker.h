#pragma once

#include "../livePipeline/OfflineLivePipelineWorker.h"
#include "PaLiveEntry.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-separation-wrapper.h"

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
    /** The engine, leased from the registry for the whole run: a re-init or destroy of the id stops the pipeline and waits for it. */
    sherpaonnx::SoEngineLease<sherpaonnx::SeparationWrapper> engine
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return "SEPARATION_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "SEPARATION_FAILED"; }
  /** The lease ends with the run, so a re-init or destroy waiting for it goes on. */
  void onRunEnded() override;

protected:
private:
  std::vector<std::shared_ptr<PaLiveEntry>> audioOutputs_;
  sherpaonnx::SoEngineLease<sherpaonnx::SeparationWrapper> engine_;
};
