#pragma once

#include "common/DetectedModelsJsValue.h"
#include "common/ProviderJsValue.h"
#include "sherpa-onnx-punct-engine-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildPunctuationInitJsValue(const PunctuationInitializeResult& load,
                                             const std::string& modelType,
                                             const std::vector<DetectedModel>& models) {
  using so::Value;
  auto out = BuildInitSuccessValue(load, modelType);
  out.Set("detectedModels", BuildDetectedModelsValue(models));
  return out;
}

}  // namespace sherpaonnx
