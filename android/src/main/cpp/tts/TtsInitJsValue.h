#pragma once

#include "common/ProviderJsValue.h"
#include "common/DetectedModelsJsValue.h"
#include "sherpa-onnx-tts-engine-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildTtsInitJsValue(const TtsInitializeResult& load, const TtsEngineConfig& config,
                                      int32_t sampleRate, int32_t numSpeakers) {
  using so::Value;
  auto out = BuildInitSuccessValue(load);
  out.Set("detectedModels", BuildDetectedModelsValue(config.detectedModels));
  out.Set("sampleRate", Value::Int(sampleRate));
  out.Set("numSpeakers", Value::Int(numSpeakers));
  out.Set("acceptsText", Value::Bool(load.acceptsText));
  return out;
}

}  // namespace sherpaonnx
