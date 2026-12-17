#pragma once

#include "OcrCapabilities.h"
#include "OcrEngineConfig.h"
#include "common/ProviderJsValue.h"

namespace sherpa_onnx::ocr {

inline so::Value BuildOcrInitJsValue(const std::string& instanceId,
                                   const OcrFamilyCapabilities& caps,
                                   const OcrInitializeResult& load) {
  using so::Value;
  auto result = sherpaonnx::BuildProviderJsValue(load.executionProvider, load.providerAttempts);
  result.Set("instanceId", Value::String(instanceId));
  result.Set("modelType", Value::String(caps.family));
  auto tasks = Value::MakeArray();
  tasks.Reserve(caps.tasks.size());
  for (const auto& task : caps.tasks) tasks.Push(Value::String(task));
  result.Set("tasks", std::move(tasks));
  auto granularities = Value::MakeArray();
  granularities.Reserve(caps.granularities.size());
  for (const auto level : caps.granularities) {
    granularities.Push(Value::String(GranularityName(level)));
  }
  result.Set("granularities", std::move(granularities));
  result.Set("supportsCrop", Value::Bool(caps.supports_crop));
  result.Set("producesElements", Value::Bool(caps.produces_elements));
  return result;
}

}  // namespace sherpa_onnx::ocr
