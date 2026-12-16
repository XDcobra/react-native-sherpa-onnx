#pragma once

#include "common/ResultText.h"
#include "common/SoValue.h"
#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-generate-error.h"

namespace sherpaonnx {

inline so::Value BuildTtsInfoJsValue(int32_t sampleRate, int32_t numSpeakers, bool acceptsText,
                                      const std::string& modelType) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(4);
  out.Set("sampleRate", Value::Int(sampleRate));
  out.Set("numSpeakers", Value::Int(numSpeakers));
  out.Set("acceptsText", Value::Bool(acceptsText));
  out.Set("modelType", Value::String(HasResultText(modelType) ? modelType : "unknown"));
  return out;
}

inline bool HasGeneratedAudio(const TtsWrapper::AudioResult& audio) {
  return !audio.samples.empty() && audio.sampleRate > 0;
}

inline TtsGenerateError TtsGenerationFailure(const TtsWrapper::AudioResult& audio) {
  return {HasResultText(audio.errorCode) ? audio.errorCode : kTtsErrorEmptyOutput,
          HasResultText(audio.errorMessage) ? audio.errorMessage : "TTS generated empty audio"};
}

// The Android worker adopts this float[] into the audio buffer. iOS adopts the vector directly.
// Neither synthesis promise returns samples.
inline so::Value BuildTtsGeneratedJsValue(TtsWrapper::AudioResult audio) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(3);
  if (!HasGeneratedAudio(audio)) {
    auto failure = TtsGenerationFailure(audio);
    out.Set("success", Value::Bool(false));
    out.Set("errorCode", Value::String(std::move(failure.code)));
    out.Set("error", Value::String(std::move(failure.message)));
    return out;
  }
  out.Set("samples", Value::Float32Array(std::move(audio.samples)));
  out.Set("sampleRate", Value::Int(audio.sampleRate));
  return out;
}

}  // namespace sherpaonnx
