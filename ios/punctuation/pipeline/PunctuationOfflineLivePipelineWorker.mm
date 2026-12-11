#include "PunctuationOfflineLivePipelineWorker.h"

#include "TxtMetaBridge.h"
#include "../core/PunctuationTextInputNormalization.hpp"
#include <stdexcept>

extern "C" bool sherpaonnx_punct_offline_add_punctuation_if_exists(
    const std::string &instanceId,
    const std::string &text,
    std::string *outText);

PunctuationOfflineLivePipelineWorker::PunctuationOfflineLivePipelineWorker(
  std::string pipelineId,
  std::string attachedSegmentationEngineId,
  std::shared_ptr<TxtLiveEntry> textInput,
  std::string textSegmentInputBufferId,
  std::shared_ptr<TxtLiveEntry> textOutput,
  std::string punctuationInstanceId,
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
    punctuationInstanceId_(std::move(punctuationInstanceId)),
    textInputNormalization_(std::move(textInputNormalization))
{
  setLiveOutputs(SoLiveOutputs(StartCodesId::Punctuation)
                     .add(SoInputKind::Text, textOutput_ ? textOutput_->bufferId : std::string()));
}

void PunctuationOfflineLivePipelineWorker::onSegmentCommitted(
  const CommittedSegmentRef &segment
) {
  if (!std::holds_alternative<CommittedSegmentText>(segment)) return;
  if (!textOutput_) {
    throw std::runtime_error("Invalid punctuation live pipeline worker state");
  }

  const auto &textSeg = std::get<CommittedSegmentText>(segment);
  if (textSeg.text.empty()) return;

  std::string punctuated;
  if (!sherpaonnx_punct_offline_add_punctuation_if_exists(
        punctuationInstanceId_,
        punct_text_input_normalization::normalize(textSeg.text, textInputNormalization_),
        &punctuated
      )) {
    throw std::runtime_error("Offline punctuation instance not found during live pipeline processing");
  }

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
