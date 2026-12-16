#pragma once

#include <algorithm>
#include <cmath>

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

// "aligned" is the engine spelling. Both the PCM slice and stored segments use "accurate".
inline std::string AlignmentTimingMode(const std::string& mode, const std::string& requestedMode) {
  if (mode == "aligned" || mode == "accurate") return "accurate";
  if (mode == "estimated" || mode == "proportional" || mode == "vad") return mode;
  return requestedMode;
}

// Apply the former Android subtitle checks before either platform counts or writes rows.
template <class Emit>
void ForEachAlignmentSubtitle(const sherpa_onnx::alignment::AlignmentResult& result, Emit emit) {
  for (const auto& item : result.subtitles) {
    if (!HasResultText(item.text)) continue;
    const double start = std::isfinite(item.start_s) ? std::max(0.0, item.start_s) : 0.0;
    const double end = std::isfinite(item.end_s) ? std::max(start, item.end_s) : start;
    emit(item.text, start, end);
  }
}

inline so::Value BuildAlignmentWrittenJsValue(const std::string& id, size_t count) {
  auto out = so::Value::MakeMap();
  out.Set("outputSegmentBufferId", so::Value::String(id));
  out.Set("segmentsWritten", so::Value::Int(count));
  return out;
}

inline so::Value BuildAlignmentSegmentJsValue(const std::string& text, const std::string& mode,
                                               const std::string& granularity) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(4);
  out.Set("text", Value::String(text));
  out.Set("timingMode", Value::String(mode));
  out.Set("granularity", Value::String(granularity));
  return out;
}

inline so::Value BuildVadAlignmentSegmentJsValue(const std::string& text, const std::string& granularity,
                                                 size_t units, size_t anchors, size_t mapped, size_t unmapped) {
  using so::Value;
  auto out = BuildAlignmentSegmentJsValue(text, "vad", granularity);
  auto meta = Value::MakeMap();
  meta.Reserve(5);
  meta.Set("mappingStrategy", Value::String("vadMonotonicWeightDP"));
  meta.Set("textUnitCount", Value::Int(units));
  meta.Set("vadAnchorCount", Value::Int(anchors));
  meta.Set("mappedUnitCount", Value::Int(mapped));
  meta.Set("unmappedVadAnchorCount", Value::Int(unmapped));
  out.Set("tokenMetadata", std::move(meta));
  return out;
}

// A PCM slice returns subtitles. For an offline write Android consumes the private rows
// before resolving the same receipt as iOS, which writes directly from the DTO.
inline so::Value BuildAlignmentResultValue(const sherpa_onnx::alignment::AlignmentResult& result,
                                            const std::string& outputId = {}, const std::string& granularity = {},
                                            const std::string& requestedMode = "accurate") {
  using so::Value;
  const auto mode = AlignmentTimingMode(result.timing_mode, requestedMode);
  auto rows = Value::MakeArray();
  rows.Reserve(result.subtitles.size());
  ForEachAlignmentSubtitle(result, [&](const std::string& text, double start, double end) {
    auto row = Value::MakeMap();
    row.Reserve(3);
    if (outputId.empty()) row.Set("text", Value::String(text));
    else row.Set("payload", BuildAlignmentSegmentJsValue(text, mode, granularity));
    row.Set("start", Value::Double(start));
    row.Set("end", Value::Double(end));
    rows.Push(std::move(row));
  });
  if (!outputId.empty()) {
    auto out = BuildAlignmentWrittenJsValue(outputId, rows.AsArray().size());
    out.Set("segmentsToWrite", std::move(rows));
    return out;
  }
  auto out = Value::MakeMap();
  out.Set("subtitles", std::move(rows));
  out.Set("timingMode", Value::String(mode));
  return out;
}

inline so::Value BuildForcedCtcResultValue(const sherpa_onnx::alignment::ForcedCtcResult& result) {
  using so::Value;
  auto tokens = Value::MakeArray();
  tokens.Reserve(result.tokens.size());
  for (const auto& token : result.tokens) {
    auto row = Value::MakeMap();
    row.Set("text", Value::String(token.text));
    row.Set("startMs", Value::Double(token.start_ms));
    row.Set("endMs", Value::Double(token.end_ms));
    tokens.Push(std::move(row));
  }
  auto diagnostics = Value::MakeMap();
  if (std::isfinite(result.diagnostics.ctc_blank_ratio)) {
    diagnostics.Set("ctcBlankRatio", Value::Double(result.diagnostics.ctc_blank_ratio));
  }
  diagnostics.Set("framesProcessed", Value::Double(result.diagnostics.frames_processed));
  auto out = Value::MakeMap();
  out.Set("tokens", std::move(tokens));
  out.Set("consumedTokenCount", Value::Int(result.consumed_token_count));
  out.Set("diagnostics", std::move(diagnostics));
  return out;
}

}  // namespace sherpaonnx
