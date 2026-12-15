#include "PunctuationOfflineLivePipelineWorker.h"

#include "TxtMetaBridge.h"
#include "../core/PunctuationTextInputNormalization.hpp"
#include <stdexcept>
#include "ort/ProviderError.h"

PunctuationOfflineLivePipelineWorker::PunctuationOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<TxtLiveEntry> textInput,
  std::string textSegmentInputBufferId,
  std::shared_ptr<TxtLiveEntry> textOutput,
  sherpaonnx::SoEngineLease<sherpaonnx::OfflinePunctuationWrapper> engine,
  std::string textInputNormalization
)
  : OfflineLivePipelineWorker(
      std::move(pipelineId),
      std::move(attachedSegmentationEngineId),
      nullptr,
      std::move(textSegmentInputBufferId),
      textInput
    ),
    textOutput_(std::move(textOutput)),
    engine_(std::move(engine)),
    textInputNormalization_(std::move(textInputNormalization))
{
  setLiveOutputs(SoLiveOutputs(StartCodesId::Punctuation)
                     .add(SoInputKind::Text, textOutput_ ? textOutput_->bufferId : std::string()));
}

void PunctuationOfflineLivePipelineWorker::onRunEnded() {
  engine_.reset();
}

void PunctuationOfflineLivePipelineWorker::onSegmentCommitted(
  const CommittedSegmentRef &segment
) {
  if (!std::holds_alternative<CommittedSegmentText>(segment)) return;
  if (!textOutput_ || !engine_) {
    throw std::runtime_error("Invalid punctuation live pipeline worker state");
  }

  const auto &textSeg = std::get<CommittedSegmentText>(segment);
  if (textSeg.text.empty()) return;

  const auto result = engine_->addPunctuation(
      punct_text_input_normalization::normalize(textSeg.text, textInputNormalization_));
  if (!result.success) {
    const std::string error = result.error.empty() ? "Offline punctuation failed" : result.error;
    if (result.outOfMemory) throw SoCodedError("PUNCTUATION_OUT_OF_MEMORY", error);
    // Off cpu the pipeline ends with PUNCTUATION_PROVIDER_FAILED.
    throw std::runtime_error(sherpa_onnx::RunErrorText(result.errorCode, error));
  }
  const std::string &punctuated = result.text;

  NSMutableDictionary *meta = [NSMutableDictionary dictionaryWithDictionary:@{
    @"__segmentReason": @"punctuation",
  }];
  if (textSeg.meta != nil) {
    [meta addEntriesFromDictionary:textSeg.meta];
  }

  std::string err;
  if (!txt_live_commit_segment(
        textOutput_,
        punctuated,
        {},
        {},
        "segmentation_engine",
        txtMetaJsonFromDict(meta),
        &err
      )) {
    throw SoOutputWriteError(
      err.empty() ? "Failed to commit punctuation text segment" : err
    );
  }

  addUnitsWritten(static_cast<int64_t>(punctuated.size()));
}
