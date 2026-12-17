#pragma once

#include "common/SoValue.h"
#include "pyannote-segmentation-session.h"

namespace sherpaonnx::diarization {

// Private JNI envelope used by the Android runtime. PCM stays in the input array.
inline so::Value BuildPyannoteSpansJsValue(const std::vector<PyannoteSpeechSpan>& spans) {
  using so::Value;
  auto list = Value::MakeArray();
  list.Reserve(spans.size());
  for (const auto& span : spans) {
    auto row = Value::MakeMap();
    row.Reserve(2);
    row.Set("start", Value::Double(span.start));
    row.Set("end", Value::Double(span.end));
    list.Push(std::move(row));
  }
  auto out = Value::MakeMap();
  out.Set("ok", Value::Bool(true));
  out.Set("spans", std::move(list));
  return out;
}

}  // namespace sherpaonnx::diarization
