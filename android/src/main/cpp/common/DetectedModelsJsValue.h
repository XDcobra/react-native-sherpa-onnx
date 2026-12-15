#pragma once

#include "SoValue.h"

namespace sherpaonnx {

// Model order and empty directories (name-only detection) are significant.
template <class Models>
so::Value BuildDetectedModelsValue(const Models& models) {
  using so::Value;
  auto list = Value::MakeArray();
  list.Reserve(models.size());
  for (const auto& model : models) {
    auto row = Value::MakeMap();
    row.Set("type", Value::String(model.type));
    row.Set("modelDir", Value::String(model.modelDir));
    list.Push(std::move(row));
  }
  return list;
}

}  // namespace sherpaonnx
