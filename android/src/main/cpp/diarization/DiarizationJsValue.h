#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/ResultText.h"
#include "common/SoValue.h"
#include "sherpa-onnx-diarization-wrapper.h"
#include "sherpa-onnx-streaming-diarization-wrapper.h"

#include "common/ProviderJsValue.h"

namespace sherpaonnx {

inline so::Value BuildDiarizationInitJsValue(const DiarizationInitializeResult& load) {
  auto out = BuildInitSuccessValue(load);
  out.Set("sampleRate", so::Value::Int(load.sampleRate));
  return out;
}

inline so::Value BuildStreamingDiarizationInitJsValue(const StreamingDiarizationInitResult& load) {
  using so::Value;
  auto out = BuildInitSuccessValue(load);
  out.Set("sampleRate", Value::Int(load.sampleRate));
  out.Set("maxSpeakers", Value::Int(load.maxSpeakers));
  out.Set("feedSamples", Value::Int(load.feedSamples));
  out.Set("strideSamples", Value::Int(load.strideSamples));
  out.Set("latencySeconds", Value::Double(load.latencySeconds));
  return out;
}

namespace diarization {

inline so::Value SegmentValue(float start, float end, int32_t speaker) {
  auto row = so::Value::MakeMap();
  row.Reserve(4);
  row.Set("start", so::Value::Double(start));
  row.Set("end", so::Value::Double(end));
  row.Set("speaker", so::Value::Int(speaker));
  return row;
}

template <class Result>
inline so::Value ResultValue(const Result& result, so::Value segments) {
  auto out = so::Value::MakeMap();
  out.Set("success", so::Value::Bool(result.success));
  out.Set("segments", std::move(segments));
  if (HasResultText(result.error)) {
    out.Set("error", so::Value::String(result.error));
  }
  if (HasResultText(result.errorCode)) {
    out.Set("errorCode", so::Value::String(result.errorCode));
  }
  return out;
}

}  // namespace diarization

// Also used for the private Android segment-buffer input on a written run.
inline so::Value BuildDiarizationSegmentsJsValue(const std::vector<DiarizationSegmentDto>& segments) {
  auto rows = so::Value::MakeArray();
  rows.Reserve(segments.size());
  for (const auto& seg : segments) {
    auto row = diarization::SegmentValue(seg.start, seg.end, seg.speaker);
    if (seg.confidence > -1.5f) row.Set("confidence", so::Value::Double(seg.confidence));
    rows.Push(std::move(row));
  }
  return rows;
}

inline int32_t DiarizationWrittenSampleRate(const DiarizationProcessResult& result, int32_t inputRate) {
  return result.sampleRate > 0 ? result.sampleRate : inputRate;
}

// A buffer run writes the timeline separately and reports its count. Recluster returns it inline.
inline so::Value BuildDiarizationProcessJsValue(DiarizationProcessResult result,
                                               std::optional<int32_t> inputRate = std::nullopt) {
  auto out = diarization::ResultValue(result, inputRate ? so::Value::MakeArray()
                                                       : BuildDiarizationSegmentsJsValue(result.segments));
  if (inputRate) {
    out.Set("segmentCount", so::Value::Int(result.segments.size()));
    result.sampleRate = DiarizationWrittenSampleRate(result, *inputRate);
  }
  out.Set("numSpeakers", so::Value::Int(result.numSpeakers));
  out.Set("sampleRate", so::Value::Int(result.sampleRate));
  if (!result.speakersPerFrame.empty()) {
    out.Set("speakersPerFrame", so::Value::Int32Array(std::move(result.speakersPerFrame)));
  }
  return out;
}

inline so::Value BuildDiarizationFeedJsValue(const StreamingDiarizationFeedResult& result) {
  auto rows = so::Value::MakeArray();
  rows.Reserve(result.segments.size());
  for (const auto& seg : result.segments) {
    rows.Push(diarization::SegmentValue(seg.start, seg.end, seg.speaker));
  }
  return diarization::ResultValue(result, std::move(rows));
}

inline so::Value BuildDiarizationClusterEmbeddingsJsValue(std::vector<DiarizationClusterEmbeddingDto> entries) {
  auto rows = so::Value::MakeArray();
  rows.Reserve(entries.size());
  for (auto& entry : entries) {
    auto row = so::Value::MakeMap();
    row.Reserve(2);
    row.Set("speaker", so::Value::Int(entry.speaker));
    row.Set("embedding", so::Value::Float32Array(std::move(entry.embedding)));
    rows.Push(std::move(row));
  }
  return rows;
}

}  // namespace sherpaonnx
