#pragma once

#include "common/SoValue.h"
#include "KwsEngineStreamResult.h"

namespace sherpaonnx {

// The Android worker reads this map. The iOS worker reads the same DTO directly.
inline so::Value BuildKwsResultJsValue(const KwsEngineStreamResult& result) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Set("keyword", Value::String(result.keyword));
  out.Set("startUs", Value::Int(result.startUs));
  auto tokens = Value::MakeArray();
  tokens.Reserve(result.tokens.size());
  for (const auto& token : result.tokens) tokens.Push(Value::String(token));
  out.Set("tokens", std::move(tokens));
  auto times = Value::MakeArray();
  times.Reserve(result.timestampsUs.size());
  for (auto time : result.timestampsUs) times.Push(Value::Int(time));
  out.Set("timestampsUs", std::move(times));
  return out;
}

}  // namespace sherpaonnx
