#pragma once

#include "../../livePipeline/OfflineLivePipelineWorker.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-audio-tagging-wrapper.h"

#include <memory>
#include <string>

class AudioTaggingOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  AudioTaggingOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<PaLiveEntry> audioInput,
    std::string audioSegmentInputBufferId,
    std::string audioInBufferId,
    std::shared_ptr<TxtLiveEntry> textOutput,
    std::string targetSegmentsOutBufferId,
    /** The engine, leased from the registry for the whole run: a re-init or destroy of the id stops the pipeline and waits for it. */
    sherpaonnx::SoEngineLease<sherpaonnx::AudioTaggingWrapper> engine,
    int32_t topK
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return "AUDIO_TAGGING_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "AUDIO_TAGGING_TAG_FAILED"; }
  /** The lease ends with the run, so a re-init or destroy waiting for it goes on. */
  void onRunEnded() override;

protected:
private:
  std::string audioInBufferId_;
  std::shared_ptr<TxtLiveEntry> textOutput_;
  std::string targetSegmentsOutBufferId_;
  sherpaonnx::SoEngineLease<sherpaonnx::AudioTaggingWrapper> engine_;
  int32_t topK_;
};
