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

inline so::Value BuildPunctuationRunValue(PunctuationAddResult result, const std::string* lang = nullptr) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(6);
  out.Set("success", Value::Bool(result.success));
  if (!result.errorCode.empty()) out.Set("errorCode", Value::String(std::move(result.errorCode)));
  out.Set("error", Value::String(std::move(result.error)));
  if (result.outOfMemory) out.Set("outOfMemory", Value::Bool(true));
  out.Set("text", Value::String(std::move(result.text)));
  if (lang) out.Set("lang", Value::String(*lang));
  return out;
}

}  // namespace sherpaonnx
