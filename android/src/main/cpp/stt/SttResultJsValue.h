#pragma once

#include "common/SoValue.h"
#include "sherpa-onnx-online-stt-engine-wrapper.h"
#include "sherpa-onnx-stt-engine-wrapper.h"

namespace sherpaonnx {

// Android workers fill text buffers from these maps. iOS fills them directly from the DTOs.
// Empty scalar strings cross JNI as present nulls, while empty tokens retain their positions.
inline so::Value SttResultText(std::string text) {
  return text.empty() ? so::Value::ExplicitNull() : so::Value::String(std::move(text));
}

inline void SetSttTokens(so::Value& out, std::vector<std::string>& strings, std::vector<int64_t>& times) {
  using so::Value;
  auto tokens = Value::MakeArray();
  tokens.Reserve(strings.size());
  for (auto& token : strings) tokens.Push(Value::String(std::move(token)));
  out.Set("tokens", std::move(tokens));
  out.Set("timestampsUs", Value::Int64Array(std::move(times)));
}

inline so::Value BuildSttRecognitionJsValue(SttRecognitionResult result) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(8);
  out.Set("text", SttResultText(std::move(result.text)));
  out.Set("lang", SttResultText(std::move(result.lang)));
  out.Set("emotion", SttResultText(std::move(result.emotion)));
  out.Set("event", SttResultText(std::move(result.event)));
  SetSttTokens(out, result.tokens, result.timestampsUs);
  out.Set("durationsUs", Value::Int64Array(std::move(result.durationsUs)));
  return out;
}

inline so::Value BuildOnlineSttResultJsValue(OnlineSttStreamResult result) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(4);
  out.Set("text", SttResultText(std::move(result.text)));
  SetSttTokens(out, result.tokens, result.timestampsUs);
  if (result.startTimeUs >= 0) out.Set("startTimeUs", Value::Int(result.startTimeUs));
  return out;
}

inline so::Value BuildOnlineSttInfoJsValue(int32_t sampleRate) {
  auto out = so::Value::MakeMap();
  out.Set("sampleRate", so::Value::Int(sampleRate));
  return out;
}

}  // namespace sherpaonnx
