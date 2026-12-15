#pragma once

#include "../livePipeline/OfflineLivePipelineWorker.h"
#include "PaLiveEntry.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-enhancement-wrapper.h"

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
    /** The engine, leased from the registry for the whole run: a re-init or destroy of the id stops the pipeline and waits for it. */
    sherpaonnx::SoEngineLease<sherpaonnx::EnhancementWrapper> engine
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return "ENHANCEMENT_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "ENHANCEMENT_FAILED"; }
  /** The lease ends with the run, so a re-init or destroy waiting for it goes on. */
  void onRunEnded() override;

protected:
private:
  std::shared_ptr<PaLiveEntry> audioOutput_;
  sherpaonnx::SoEngineLease<sherpaonnx::EnhancementWrapper> engine_;
};
