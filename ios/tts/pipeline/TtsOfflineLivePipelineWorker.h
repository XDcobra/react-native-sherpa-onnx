#pragma once

#include "../../livePipeline/OfflineLivePipelineWorker.h"
#include "../engine/TtsEngineStore.h"
#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-generation-options.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

class TtsOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  /**
   * `engine`: the engine, leased from the registry for the whole run of the pipeline (a re-init or
   * destroy of the id stops the pipeline and waits for this lease, which the worker thread ends
   * when its loop ends). `generation`: the options resolved once at the start (the shared parser);
   * `cloning`: the options of the engine call built from them (reference audio attached), or none
   * for the plain path.
   */
  TtsOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<TxtLiveEntry> textInput,
    std::shared_ptr<PaLiveEntry> audioOutput,
    TtsLease engine,
    sherpaonnx::TtsGenerationOptions generation,
    std::optional<sherpaonnx::VoiceCloneOptions> cloning
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return sherpaonnx::kTtsErrorOom; }
  std::string failureCode() const override { return sherpaonnx::kTtsErrorGenerate; }
  // Native TTS codes (TTS_LEXICON_MISSING, ...) are kept as the pipeline error code.
  // Without a lexicon every plain-text segment fails the same way.
  std::vector<std::string> fatalFailureCodes() const override { return {sherpaonnx::kTtsErrorLexiconMissing}; }

protected:
  /** The lease ends with the run, so a re-init or destroy of the instance can go on. */
  void onRunEnded() override;

private:
  std::shared_ptr<PaLiveEntry> audioOutput_;
  TtsLease engine_;
  sherpaonnx::TtsGenerationOptions generation_;
  std::optional<sherpaonnx::VoiceCloneOptions> cloning_;
};
