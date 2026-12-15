#pragma once

#include "common/ProviderJsValue.h"
#include "common/DetectedModelsJsValue.h"
#include "sherpa-onnx-separation-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildSeparationInitJsValue(const SeparationInitializeResult& load) {
  using so::Value;
  auto out = BuildInitSuccessValue(load, load.modelType);
  out.Set("detectedModels", BuildDetectedModelsValue(load.detectedModels));
  out.Set("sampleRate", Value::Int(load.sampleRate));
  out.Set("numStems", Value::Int(load.numStems));
  return out;
}

}  // namespace sherpaonnx
