#pragma once

#include "DetectedModelsJsValue.h"
#include "ResultText.h"
#include "ocr/OcrDetect.h"
#include "sherpa-onnx-model-detect-unified.h"
#include "sherpa-onnx-model-path-fill.h"

namespace sherpaonnx {
namespace detect_value {

using so::Value;

inline void OptionalString(Value& out, const char* key, const std::string& s) {
  if (HasResultText(s)) out.Set(key, Value::String(s));
}

inline void StringMap(Value& out, const char* key, const std::map<std::string, std::string>& entries) {
  auto values = Value::MakeMap();
  for (const auto& [name, value] : entries) OptionalString(values, name.c_str(), value);
  if (!values.AsMap().empty()) out.Set(key, std::move(values));
}

inline const std::string& Source(const std::string& s) { return s; }
inline const char* Source(DetectionSource s) { return DetectionSourceToLiteral(s); }

template <class Result, class Languages>
Value Envelope(const Result& result, bool success, bool streaming, const std::string& type,
               const std::string& error, const Languages& languages,
               const std::map<std::string, std::string>& paths) {
  auto out = Value::MakeMap();
  out.Set("success", Value::Bool(success));
  out.Set("isStreaming", Value::Bool(streaming));
  out.Set("detectedModels", BuildDetectedModelsValue(result.detectedModels));
  OptionalString(out, "modelType", type);
  OptionalString(out, "error", error);
  OptionalString(out, "quantization", result.quantization);
  StringMap(out, "paths", paths);
  if (!result.detectionSources.empty()) {
    auto sources = Value::MakeArray();
    for (const auto& s : result.detectionSources) sources.Push(Value::String(Source(s)));
    out.Set("detectionSources", std::move(sources));
  }
  if (!languages.empty()) {
    auto rows = Value::MakeArray();
    rows.Reserve(languages.size());
    for (const auto& lang : languages) {
      auto row = Value::MakeMap();
      row.Set("iso6391Hint", Value::String(lang.iso6391Hint));
      row.Set("id", Value::String(lang.id));
      rows.Push(std::move(row));
    }
    out.Set("languages", std::move(rows));
  }
  return out;
}

template <class Result>
Value Engine(const Result& r, const char* type, bool streaming) {
  return Envelope(r, r.ok, streaming, type, r.error, r.derivedLanguages, ModelPathsToStringMap(r.paths));
}

}  // namespace detect_value

// The same streaming flags as the public detect facades, including on misses.
inline so::Value BuildDetectResultValue(const DiarizationDetectResult& r) {
  return detect_value::Engine(r, DiarizationModelKindToString(r.selectedKind), r.isStreaming);
}

inline so::Value BuildDetectResultValue(const SeparationDetectResult& r) {
  return detect_value::Engine(r, SeparationModelKindToString(r.selectedKind), false);
}

inline so::Value BuildDetectResultValue(const SpeakerEmbeddingDetectResult& r) {
  return detect_value::Engine(r, SpeakerEmbeddingModelKindToString(r.selectedKind), r.isStreaming);
}

inline so::Value BuildDetectResultValue(const LanguageIdDetectResult& r) {
  return detect_value::Engine(r, LanguageIdModelKindToString(r.selectedKind), r.isStreaming);
}

inline so::Value BuildDetectResultValue(const AudioTaggingDetectResult& r) {
  return detect_value::Engine(r, AudioTaggingModelKindToString(r.selectedKind), r.isStreaming);
}

inline so::Value BuildDetectResultValue(const VadDetectResult& r) {
  return detect_value::Engine(r, VadModelKindToString(r.selectedKind), r.isStreaming);
}

inline so::Value BuildDetectResultValue(const EnhancementDetectResult& r) {
  return detect_value::Engine(r, EnhancementModelKindToString(r.selectedKind), r.isStreaming);
}

inline so::Value BuildDetectResultValue(const KwsDetectResult& r) {
  return detect_value::Engine(r, KwsModelKindToString(r.selectedKind), r.isStreaming);
}

inline so::Value BuildDetectResultValue(const PunctuationDetectResult& r) {
  return detect_value::Engine(r, PunctuationModelKindToString(r.selectedKind), r.isStreaming);
}

inline so::Value BuildDetectResultValue(const AlignmentDetectResult& r) {
  return detect_value::Engine(r, AlignmentModelKindToString(r.selectedKind), false);
}

inline so::Value BuildDetectResultValue(const SttDetectResult& r) {
  auto out = detect_value::Engine(r, SttModelKindToString(r.selectedKind), r.isStreaming);
  out.Set("isHardwareSpecificUnsupported", so::Value::Bool(r.isHardwareSpecificUnsupported));
  return out;
}

inline so::Value BuildDetectResultValue(const TtsDetectResult& r) {
  using so::Value;
  auto out = detect_value::Engine(r, TtsModelKindToString(r.selectedKind), true);
  detect_value::OptionalString(out, "sizeTier", r.sizeTier);
  if (r.numSpeakers >= 0) out.Set("numSpeakers", Value::Int(r.numSpeakers));
  if (!r.lexiconLanguages.empty()) {
    auto list = Value::MakeArray();
    for (const auto& lang : r.lexiconLanguages) {
      auto row = Value::MakeMap();
      row.Set("id", Value::String(lang.languageId));
      row.Set("path", Value::String(lang.path));
      list.Push(std::move(row));
    }
    out.Set("lexiconLanguages", std::move(list));
  }
  return out;
}

inline so::Value BuildDetectResultValue(const sherpa_onnx::ocr::OcrDetectResult& r) {
  using so::Value;
  auto out = detect_value::Envelope(r, r.ok, false, r.modelType, r.errorMessage, r.languages,
                                    ModelPathsToStringMap(r.paths));
  detect_value::OptionalString(out, "family", r.family);
  detect_value::OptionalString(out, "sizeTier", r.sizeTier);
  detect_value::OptionalString(out, "errorCode", r.errorCode);
  detect_value::OptionalString(out, "errorMessage", r.errorMessage);
  out.Set("hasDet", Value::Bool(r.hasDet));
  out.Set("hasRec", Value::Bool(r.hasRec));
  out.Set("hasCls", Value::Bool(r.hasCls));
  out.Set("hasRecYml", Value::Bool(r.hasRecYml));
  return out;
}

inline so::Value BuildDetectResultValue(const UnifiedModelDetectResult& r) {
  auto out = detect_value::Envelope(r, r.success, r.isStreaming, r.modelType, r.error, r.languages, r.paths);
  out.Set("matched", so::Value::Bool(r.matched));
  if (r.isHardwareSpecificUnsupported) out.Set("isHardwareSpecificUnsupported", so::Value::Bool(true));
  detect_value::OptionalString(out, "category", r.category);
  detect_value::OptionalString(out, "sizeTier", r.sizeTier);
  detect_value::StringMap(out, "qnn", r.qnn);
  return out;
}

}  // namespace sherpaonnx
