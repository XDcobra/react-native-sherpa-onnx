#pragma once

#include <cmath>
#include <unordered_map>

#include "common/ProviderJsValue.h"
#include "segmentbuffer/SegTypes.h"
#include "sherpa-onnx-slid-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildSlidInitJsValue(const SlidInitializeResult& load) {
  auto out = BuildProviderJsValue(load.executionProvider, load.providerAttempts);
  out.Set("success", so::Value::Bool(true));
  return out;
}

inline so::Value BuildSlidIdentifyJsValue(const std::string& lang, int64_t durationUs, double elapsedMs) {
  auto out = so::Value::MakeMap();
  out.Set("lang", so::Value::String(lang));
  out.Set("audioDurationUs", so::Value::Double(durationUs));
  out.Set("elapsedMs", so::Value::Double(elapsedMs));
  return out;
}

struct SlidLabel {
  int32_t startSample;
  int32_t endSample;
  int64_t durationUs;
  std::string lang;
};

inline so::Value BuildSlidLabelsJsValue(const std::vector<SlidLabel>& labels, int sampleRate) {
  using so::Value;
  auto segments = Value::MakeArray();
  segments.Reserve(labels.size());
  auto switches = Value::MakeArray();
  std::unordered_map<std::string, double> durations;
  double total = 0;
  std::string previous;
  for (size_t i = 0; i < labels.size(); ++i) {
    const auto& label = labels[i];
    const auto start = seg_frames_to_us(label.startSample, sampleRate);
    const auto end = seg_frames_to_us(label.endSample, sampleRate);
    const auto duration = label.durationUs > 0 ? label.durationUs :
        seg_frames_to_us(static_cast<int64_t>(label.endSample) - label.startSample, sampleRate);
    auto row = Value::MakeMap();
    row.Set("segmentIndex", Value::Int(i));
    row.Set("startUs", Value::Double(start));
    row.Set("endUs", Value::Double(end));
    row.Set("durationUs", Value::Double(duration));
    row.Set("lang", Value::String(label.lang));
    segments.Push(std::move(row));

    if (label.lang.empty()) continue;
    durations[label.lang] += duration;
    total += duration;
    if (previous != label.lang) {
      auto change = Value::MakeMap();
      change.Set("atUs", Value::Double(start));
      change.Set("from", previous.empty() ? Value::ExplicitNull() : Value::String(previous));
      change.Set("to", Value::String(label.lang));
      change.Set("segmentIndex", Value::Int(i));
      switches.Push(std::move(change));
      previous = label.lang;
    }
  }

  auto distribution = Value::MakeMap();
  std::string dominant;
  if (total > 0) {
    // Resolve equal durations in first-appearance order, like the TS fallback.
    double longest = -1;
    for (const auto& label : labels) {
      auto it = durations.find(label.lang);
      if (it == durations.end()) continue;
      const auto duration = it->second;
      if (duration > longest) {
        longest = duration;
        dominant = label.lang;
      }
      distribution.Set(label.lang, Value::Double(std::round(duration / total * 10000.0) / 10000.0));
      durations.erase(it);
    }
  }
  auto out = Value::MakeMap();
  out.Set("labeledCount", Value::Int(labels.size()));
  out.Set("dominantLanguage", Value::String(dominant));
  out.Set("distribution", std::move(distribution));
  out.Set("segments", std::move(segments));
  out.Set("switches", std::move(switches));
  return out;
}

}  // namespace sherpaonnx
