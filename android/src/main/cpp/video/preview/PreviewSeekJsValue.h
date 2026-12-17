#pragma once

#include "PreviewPlayer.h"
#include "common/SoValue.h"

namespace sherpa_onnx::video::preview {

inline so::Value BuildPreviewSeekJsValue(const PreviewSeekOutcome& outcome) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(3);
  out.Set("status", Value::String(outcome.result));
  out.Set("requestedUs", Value::Int(outcome.requestedUs));
  out.Set("actualUs", Value::Int(outcome.actualUs));
  return out;
}

}  // namespace sherpa_onnx::video::preview
