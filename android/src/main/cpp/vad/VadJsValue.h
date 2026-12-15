#pragma once

#include "common/ProviderJsValue.h"
#include "sherpa-onnx-vad-engine-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildVadInitJsValue(const VadEngineInitializeResult& load) {
  return BuildProviderJsValue(load.executionProvider, load.providerAttempts);
}

inline so::Value BuildVadSegmentsJsValue(const std::vector<VadEngineSegment>& segments) {
  using so::Value;
  auto list = Value::MakeArray();
  list.Reserve(segments.size());
  for (const auto& segment : segments) {
    auto row = Value::MakeMap();
    row.Set("startSample", Value::Int(segment.startSample));
    row.Set("endSample", Value::Int(segment.endSample));
    row.Set("durationUs", Value::Int(segment.durationUs));
    list.Push(std::move(row));
  }
  return list;
}

inline so::Value BuildVadRunJsValue(int64_t chunks, int64_t frames, int64_t count, int64_t speechUs) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Set("chunksProcessed", Value::Double(chunks));
  out.Set("unitsRead", Value::Double(frames));
  out.Set("unitsWritten", Value::Double(count));
  out.Set("segmentCount", Value::Double(count));
  out.Set("speechDurationUs", Value::Double(speechUs));
  return out;
}

}  // namespace sherpaonnx
