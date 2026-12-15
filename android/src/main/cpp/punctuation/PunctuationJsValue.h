#pragma once

#include "common/ProviderJsValue.h"
#include "sherpa-onnx-punct-engine-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildPunctuationInitJsValue(const PunctuationInitializeResult& load,
                                             const std::string& modelType,
                                             const std::vector<DetectedModel>& models) {
  using so::Value;
  auto out = BuildProviderJsValue(load.executionProvider, load.providerAttempts);
  out.Set("success", Value::Bool(true));
  out.Set("modelType", Value::String(modelType));
  auto list = Value::MakeArray();
  list.Reserve(models.size());
  for (const auto& model : models) {
    auto row = Value::MakeMap();
    row.Set("type", Value::String(model.type));
    row.Set("modelDir", Value::String(model.modelDir));
    list.Push(std::move(row));
  }
  out.Set("detectedModels", std::move(list));
  return out;
}

}  // namespace sherpaonnx
