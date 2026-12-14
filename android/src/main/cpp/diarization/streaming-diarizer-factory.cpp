#include "streaming-diarizer-factory.h"

#include "sherpa-onnx-model-detect.h"
#include "sortformer-streaming-model.h"

#include <stdexcept>

namespace sherpaonnx::diarization {

std::unique_ptr<IStreamingDiarizer> CreateStreamingDiarizer(
    const std::string& model_type) {
  // The model kind table is the one parse rule (trimmed, case-insensitive, "auto" sentinel).
  // Sortformer is the only streaming contract: Nemotron-3 and Sortformer v2.1 share
  // SortformerStreamingModel.
  if (!model_kinds::IsAutoModelType(model_type) &&
      ParseDiarizationModelType(model_type) != DiarizationModelKind::kSortformer) {
    throw std::invalid_argument("Unsupported streaming diarization modelType: " + model_type);
  }
  return std::make_unique<SortformerStreamingModel>();
}

}  // namespace sherpaonnx::diarization
