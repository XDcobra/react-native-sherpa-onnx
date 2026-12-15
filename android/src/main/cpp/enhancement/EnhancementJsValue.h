#pragma once

#include "common/ProviderJsValue.h"
#include "common/DetectedModelsJsValue.h"
#include "sherpa-onnx-enhancement-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildEnhancementInitJsValue(const EnhancementInitializeResult& load, bool streaming) {
  using so::Value;
  auto out = BuildInitSuccessValue(load, load.modelType);
  out.Set("sampleRate", Value::Int(load.sampleRate));
  if (streaming) {
    out.Set("frameShiftInSamples", Value::Int(load.frameShiftInSamples));
  } else {
    out.Set("detectedModels", BuildDetectedModelsValue(load.detectedModels));
  }
  return out;
}

}  // namespace sherpaonnx
