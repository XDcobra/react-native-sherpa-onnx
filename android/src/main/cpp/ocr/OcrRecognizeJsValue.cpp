#include "OcrRecognizeJsValue.h"

#include <utility>

namespace sherpa_onnx {
namespace ocr {
namespace {

so::Value QuadValue(const OcrQuad& quad) {
  so::Value out = so::Value::MakeArray();
  out.Reserve(8);
  for (int i = 0; i < 8; ++i) out.Push(so::Value::Double(static_cast<double>(quad.xy[i])));
  return out;
}

so::Value ElementValue(const OcrLayoutElement& element) {
  so::Value out = so::Value::MakeMap();
  out.Reserve(7);
  out.Set("kind", so::Value::String(OcrElementKindName(element.kind)));
  out.Set("frameIndex", so::Value::Int(element.frame_index));
  if (element.has_quad) out.Set("quad", QuadValue(element.quad));
  if (element.has_utf16) {
    out.Set("utf16Start", so::Value::Int(element.utf16_start));
    out.Set("utf16End", so::Value::Int(element.utf16_end));
  }
  if (element.heading_level) {
    out.Set("headingLevel", so::Value::Int(*element.heading_level));
  }
  if (element.checked) out.Set("checked", so::Value::Bool(*element.checked));
  return out;
}

}  // namespace

so::Value BuildOcrRecognizeSuccessValue(const std::string& family, OcrResult&& result) {
  so::Value out = so::Value::MakeMap();
  out.Reserve(8);
  out.Set("family", so::Value::String(family));
  out.Set("spanCount", so::Value::Int(static_cast<int64_t>(result.spans.size())));
  out.Set("raw", so::Value::String(std::move(result.raw_utf8)));
  out.Set("instructionSpec", so::Value::String(std::move(result.instruction_spec)));
  if (IsOcrVlmFamily(family)) {
    out.Set("stopReason", so::Value::String(std::move(result.stop_reason)));
    out.Set("complete", so::Value::Bool(result.complete));
  }
  if (result.has_content) {
    so::Value content = so::Value::MakeMap();
    content.Reserve(3);
    content.Set("format", so::Value::String(OcrContentFormatName(result.content.format)));
    content.Set("value", so::Value::String(std::move(result.content.value)));
    if (!result.content.language.empty()) {
      content.Set("language", so::Value::String(result.content.language));
    }
    out.Set("content", std::move(content));
  }
  so::Value elements = so::Value::MakeArray();
  elements.Reserve(result.elements.size());
  for (const auto& element : result.elements) elements.Push(ElementValue(element));
  out.Set("elements", std::move(elements));
  return out;
}

}  // namespace ocr
}  // namespace sherpa_onnx
