#pragma once

#include "ResultText.h"
#include "SoValue.h"
#include "../ort/ProviderAttemptInfo.h"

namespace sherpaonnx {

// Same optional fields and order of attempts as ProviderLadderResult::AttemptsJson.
inline so::Value BuildProviderJsValue(
    const std::string& provider, const std::vector<sherpa_onnx::ProviderAttemptInfo>& attempts) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Set("executionProvider", Value::String(provider.empty() ? "cpu" : provider));
  auto list = Value::MakeArray();
  list.Reserve(attempts.size());
  for (const auto& attempt : attempts) {
    auto row = Value::MakeMap();
    row.Set("provider", Value::String(attempt.provider));
    if (!attempt.model.empty()) row.Set("model", Value::String(attempt.model));
    row.Set("outcome", Value::String(attempt.outcome));
    if (!attempt.reason.empty()) row.Set("reason", Value::String(attempt.reason));
    if (!attempt.message.empty()) row.Set("message", Value::String(attempt.message));
    row.Set("durationMs", Value::Double(attempt.duration_ms));
    list.Push(std::move(row));
  }
  out.Set("providerAttempts", std::move(list));
  return out;
}

// For init contracts that expose success. VAD and alignment keep it private.
template <class Load>
so::Value BuildInitSuccessValue(const Load& load) {
  auto out = BuildProviderJsValue(load.executionProvider, load.providerAttempts);
  out.Set("success", so::Value::Bool(true));
  return out;
}

// Only the init contracts that already expose modelType use this overload.
template <class Load>
so::Value BuildInitSuccessValue(const Load& load, const std::string& modelType) {
  auto out = BuildInitSuccessValue(load);
  out.Set("modelType", so::Value::String(HasResultText(modelType) ? modelType : "unknown"));
  return out;
}

}  // namespace sherpaonnx
