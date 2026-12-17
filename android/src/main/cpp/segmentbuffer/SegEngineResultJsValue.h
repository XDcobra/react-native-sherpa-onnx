#pragma once

#include "SegEngine.h"
#include "common/SoValue.h"

inline so::Value BuildSegEnginePolicyJsValue(const SegEnginePolicy& policy) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(19);
  out.Set("evaluator", Value::String(policy.evaluator));
  out.Set("maxLengthChars", Value::Int(policy.maxLengthChars));
  out.Set("sentenceBoundary", Value::Bool(policy.sentenceBoundary));
  if (!policy.sentenceBoundaryChars.empty()) {
    auto chars = Value::MakeArray();
    chars.Reserve(policy.sentenceBoundaryChars.size());
    for (const auto& value : policy.sentenceBoundaryChars) chars.Push(Value::String(value));
    out.Set("sentenceBoundaryChars", std::move(chars));
  }
  out.Set("silenceThresholdMs", Value::Int(policy.silenceThresholdMs));
  out.Set("energyThresholdDb", Value::Double(policy.energyThresholdDb));
  out.Set("minSegmentMs", Value::Int(policy.minSegmentMs));
  out.Set("maxSegmentMs", Value::Int(policy.maxSegmentMs));
  out.Set("hangoverMs", Value::Int(policy.hangoverMs));
  out.Set("checkpointIntervalMs", Value::Int(policy.checkpointIntervalMs));
  out.Set("punctuationInstanceId", Value::String(policy.punctuationInstanceId));
  out.Set("vadThreshold", Value::Double(policy.vadThreshold));
  out.Set("vadMinSpeechMs", Value::Int(policy.vadMinSpeechMs));
  out.Set("vadMinSilenceMs", Value::Int(policy.vadMinSilenceMs));
  out.Set("windowShiftRatio", Value::Double(policy.windowShiftRatio));
  out.Set("minDurationOnMs", Value::Double(policy.minDurationOn * 1000.0));
  out.Set("minDurationOffMs", Value::Double(policy.minDurationOff * 1000.0));
  if (!policy.modelPath.empty()) {
    auto model = Value::MakeMap();
    model.Set("kind", Value::String("fs"));
    model.Set("path", Value::String(policy.modelPath));
    out.Set("modelPath", std::move(model));
  }
  if (!policy.modelType.empty()) out.Set("modelType", Value::String(policy.modelType));
  return out;
}

inline so::Value BuildSegEngineInfoJsValue(const SegEngineInfoSnapshot& info) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(8);
  out.Set("engineId", Value::String(info.engineId));
  out.Set("attachedBufferId", Value::String(info.attachedBufferId));
  out.Set("domain", Value::String(info.domain));
  out.Set("policy", BuildSegEnginePolicyJsValue(info.policy));
  out.Set("state", Value::String(info.state == "active" ? "active" : "detached"));
  out.Set("totalSegmentsCommitted", Value::Int(info.totalSegmentsCommitted));
  if (!info.lastSegmentId.empty()) out.Set("lastSegmentId", Value::String(info.lastSegmentId));
  if (!info.segmentBufferId.empty()) out.Set("segmentBufferId", Value::String(info.segmentBufferId));
  return out;
}

inline so::Value BuildSegOfflineJsValue(bool textDomain, const std::string& sourceBufferId,
                                      const std::string& outBufferId, int count,
                                      const std::vector<SegOfflineTextSegment>& segments) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(5);
  out.Set("bufferId", Value::String(textDomain ? sourceBufferId : outBufferId));
  out.Set("kind", Value::String(textDomain ? "offlineTextBuffer" : "offlineSegmentBuffer"));
  out.Set("state", Value::String("immutable"));
  out.Set("segmentCount", Value::Int(count));
  if (textDomain) {
    auto list = Value::MakeArray();
    list.Reserve(segments.size());
    for (const auto& segment : segments) {
      auto row = Value::MakeMap();
      row.Reserve(6);
      row.Set("segmentId", Value::String(segment.segmentId));
      row.Set("startOffset", Value::Int(segment.startOffset));
      row.Set("endOffset", Value::Int(segment.endOffset));
      row.Set("reason", Value::String(segment.reason));
      row.Set("source", Value::String(segment.source));
      row.Set("text", Value::String(segment.text));
      list.Push(std::move(row));
    }
    out.Set("segments", std::move(list));
  } else {
    out.Set("sourceAudioBufferId", Value::String(sourceBufferId));
  }
  return out;
}
