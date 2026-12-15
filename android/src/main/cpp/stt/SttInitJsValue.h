#pragma once

#include "common/ProviderJsValue.h"
#include "common/DetectedModelsJsValue.h"
#include "sherpa-onnx-stt-engine-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildSttInitJsValue(const SttInitializeResult& load) {
  auto out = BuildInitSuccessValue(load, load.modelType);
  out.Set("decodingMethod", so::Value::String(load.decodingMethod));
  out.Set("detectedModels", BuildDetectedModelsValue(load.detectedModels));
  return out;
}

}  // namespace sherpaonnx
