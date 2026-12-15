#pragma once

#include "common/ProviderJsValue.h"
#include "alignment-engine-config.h"
#include "sherpa_onnx_alignment_engine.hpp"

namespace sherpaonnx {

inline so::Value BuildAlignmentInitJsValue(const AlignmentInitializeResult& load,
                                            const AlignmentEngineConfig& config, const std::string& id) {
  using so::Value;
  auto out = config.hasModel ? BuildProviderJsValue(load.executionProvider, load.providerAttempts)
                             : Value::MakeMap();
  out.Set("instanceId", Value::String(id));
  out.Set("hasModel", Value::Bool(config.hasModel));
  if (config.hasModel && !config.vocabPath.empty()) out.Set("vocabPath", Value::String(config.vocabPath));
  return out;
}

// Preserve the original JNI maps, including present nulls for empty text.
inline so::Value BuildAlignmentResultValue(const sherpa_onnx::alignment::AlignmentResult& result) {
  using so::Value;
  auto rows = Value::MakeArray();
  rows.Reserve(result.subtitles.size());
  for (const auto& item : result.subtitles) {
    auto row = Value::MakeMap();
    row.Set("text", item.text.empty() ? Value::ExplicitNull() : Value::String(item.text));
    row.Set("start", Value::Double(item.start_s));
    row.Set("end", Value::Double(item.end_s));
    rows.Push(std::move(row));
  }
  auto out = Value::MakeMap();
  out.Set("subtitles", std::move(rows));
  out.Set("timingMode", result.timing_mode.empty() ? Value::ExplicitNull() : Value::String(result.timing_mode));
  return out;
}

inline so::Value BuildForcedCtcResultValue(const sherpa_onnx::alignment::ForcedCtcResult& result) {
  using so::Value;
  auto tokens = Value::MakeArray();
  tokens.Reserve(result.tokens.size());
  for (const auto& token : result.tokens) {
    auto row = Value::MakeMap();
    row.Set("text", token.text.empty() ? Value::ExplicitNull() : Value::String(token.text));
    row.Set("startMs", Value::Double(token.start_ms));
    row.Set("endMs", Value::Double(token.end_ms));
    tokens.Push(std::move(row));
  }
  auto diagnostics = Value::MakeMap();
  diagnostics.Set("ctcBlankRatio", Value::Double(result.diagnostics.ctc_blank_ratio));
  diagnostics.Set("framesProcessed", Value::Double(result.diagnostics.frames_processed));
  auto out = Value::MakeMap();
  out.Set("tokens", std::move(tokens));
  out.Set("consumedTokenCount", Value::Int(result.consumed_token_count));
  out.Set("diagnostics", std::move(diagnostics));
  return out;
}

}  // namespace sherpaonnx
