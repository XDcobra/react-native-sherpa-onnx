#pragma once

#include "common/SoValue.h"
#include "sherpa-onnx-audio-tagging-wrapper.h"

#include "common/ProviderJsValue.h"

namespace sherpaonnx {

inline so::Value BuildAudioTaggingInitJsValue(const AudioTaggingInitializeResult& load,
                                               const AudioTaggingEngineConfig& config) {
  auto out = BuildInitSuccessValue(load, config.modelType);
  out.Set("topK", so::Value::Int(config.topK));
  return out;
}

inline so::Value BuildAudioTaggingJsValue(const std::vector<AudioTaggingEvent>& events,
                                          int32_t topK, int64_t durationUs, double elapsedMs) {
  using so::Value;
  auto list = Value::MakeArray();
  list.Reserve(events.size());
  for (const auto& event : events) {
    auto row = Value::MakeMap();
    row.Set("name", Value::String(event.name));
    row.Set("index", Value::Int(event.index));
    row.Set("prob", Value::Double(event.prob));
    list.Push(std::move(row));
  }
  auto out = Value::MakeMap();
  out.Set("events", std::move(list));
  out.Set("topK", Value::Int(topK));
  out.Set("audioDurationUs", Value::Double(durationUs));
  out.Set("elapsedMs", Value::Double(elapsedMs));
  return out;
}

}  // namespace sherpaonnx
