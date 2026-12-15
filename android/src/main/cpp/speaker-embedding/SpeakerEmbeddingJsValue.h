#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/ResultText.h"
#include "common/SoValue.h"
#include "speaker-embedding-types.h"

#include "common/ProviderJsValue.h"
#include "sherpa-onnx-speaker-embedding-wrapper.h"

namespace sherpaonnx {

inline so::Value BuildSpeakerEmbeddingInitJsValue(const SpeakerEmbeddingInitializeResult& load) {
  auto out = BuildInitSuccessValue(load, load.modelType);
  out.Set("dim", so::Value::Int(load.dim));
  return out;
}

inline so::Value BuildSpeakerManagerInitJsValue() {
  auto out = so::Value::MakeMap();
  out.Set("success", so::Value::Bool(true));
  return out;
}

// A clamped-away compute range is an empty vector. Only a missing manager entry is null.
inline so::Value BuildSpeakerEmbeddingJsValue(std::optional<std::vector<float>> embedding) {
  auto out = so::Value::MakeMap();
  out.Set("embedding", embedding ? so::Value::Float32Array(std::move(*embedding))
                                 : so::Value::ExplicitNull());
  return out;
}

// Enrollment returns every retained row concatenated in input order, even if add failed.
// A standalone manager add only reports ok. An empty enrollment still has an array.
inline so::Value BuildSpeakerManagerAddJsValue(bool ok, std::optional<std::vector<float>> embeddings) {
  auto out = so::Value::MakeMap();
  out.Set("ok", so::Value::Bool(ok));
  if (embeddings) out.Set("embeddings", so::Value::Float32Array(std::move(*embeddings)));
  return out;
}

inline std::string SpeakerComputeErrorMessage(const std::string& message) {
  return HasResultText(message) ? message : "Speaker embedding compute failed";
}

inline std::string SpeakerComputeErrorCode(const std::string& code) {
  return HasResultText(code) ? code : speaker_embedding::kErrCompute;
}

}  // namespace sherpaonnx
