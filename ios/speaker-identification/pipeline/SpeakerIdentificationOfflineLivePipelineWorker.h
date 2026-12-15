#pragma once

#include "../../livePipeline/OfflineLivePipelineWorker.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-speaker-embedding-init.h"
#include "sherpa-onnx-speaker-embedding-wrapper.h"
#include "speaker-identification-codes.h"

#include <memory>
#include <string>
#include <vector>

class SpeakerIdentificationOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  SpeakerIdentificationOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<PaLiveEntry> audioInput,
    std::string audioSegmentInputBufferId,
    std::string audioInBufferId,
    std::string segmentsOutBufferId,
    /** The extractor and the manager, leased from the shared registries for the whole run: a re-init or destroy of either stops the pipeline and waits for it. */
    sherpaonnx::SoEngineLease<sherpaonnx::SpeakerEmbeddingExtractorWrapper> extractor,
    sherpaonnx::SoEngineLease<sherpaonnx::SpeakerEmbeddingManagerWrapper> manager,
    float threshold
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  /** The leases end with the run, so a re-init or destroy waiting for them goes on. */
  void onRunEnded() override;
  std::string outOfMemoryCode() const override { return sherpaonnx::speaker_identification::kErrOutOfMemory; }
  std::string failureCode() const override { return sherpaonnx::speaker_identification::kErrLabelFailed; }
  /** The extractor's own out-of-memory code (a coded native error) is this module's out-of-memory (as on Android). */
  std::vector<std::string> outOfMemoryAliasCodes() const override { return {sherpaonnx::kSpeakerEmbeddingCodes.outOfMemory}; }

protected:
private:
  std::string audioInBufferId_;
  std::string segmentsOutBufferId_;
  sherpaonnx::SoEngineLease<sherpaonnx::SpeakerEmbeddingExtractorWrapper> extractor_;
  sherpaonnx::SoEngineLease<sherpaonnx::SpeakerEmbeddingManagerWrapper> manager_;
  float threshold_ = 0.5f;
};
