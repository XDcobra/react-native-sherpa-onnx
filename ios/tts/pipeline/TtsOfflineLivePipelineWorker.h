#pragma once

#include "../../livePipeline/OfflineLivePipelineWorker.h"
#include "sherpa-onnx-tts-engine-wrapper.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

class TtsOfflineLivePipelineWorker : public OfflineLivePipelineWorker {
public:
  TtsOfflineLivePipelineWorker(
    std::string pipelineId,
    std::string attachedSegmentationEngineId,
    std::shared_ptr<TxtLiveEntry> textInput,
    std::shared_ptr<PaLiveEntry> audioOutput,
    std::shared_ptr<sherpaonnx::TtsWrapper> wrapper,
    int32_t defaultSid,
    float defaultSpeed,
    std::optional<sherpaonnx::VoiceCloneOptions> voiceClone,
    std::optional<std::string> defaultLang = std::nullopt,
    std::optional<int32_t> defaultNumSteps = std::nullopt,
    std::vector<std::vector<int32_t>> defaultPhonemeCodepoints = {},
    std::vector<std::vector<std::string>> defaultTokens = {}
  );

protected:
  void onSegmentCommitted(const CommittedSegmentRef &segment) override;
  std::string outOfMemoryCode() const override { return "TTS_OUT_OF_MEMORY"; }
  std::string failureCode() const override { return "TTS_GENERATE_FAILED"; }
  // Native TTS codes (TTS_LEXICON_MISSING, ...) are kept as the pipeline error code.
  std::string moduleCodePrefix() const override { return "TTS_"; }
  // Without a lexicon every plain-text segment fails the same way.
  std::vector<std::string> fatalFailureCodes() const override { return {"TTS_LEXICON_MISSING"}; }

protected:
  bool isOutputFinalized() const override { return isFinished(audioOutput_); }

private:
  std::shared_ptr<PaLiveEntry> audioOutput_;
  std::shared_ptr<sherpaonnx::TtsWrapper> wrapper_;
  int32_t defaultSid_ = 0;
  float defaultSpeed_ = 1.0f;
  std::optional<sherpaonnx::VoiceCloneOptions> voiceClone_;
  std::optional<std::string> defaultLang_;
  std::optional<int32_t> defaultNumSteps_;
  std::vector<std::vector<int32_t>> defaultPhonemeCodepoints_;
  std::vector<std::vector<std::string>> defaultTokens_;
};
