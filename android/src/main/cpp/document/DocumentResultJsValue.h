#pragma once

#include "DocStructureJsValue.h"
#include "DocTypes.h"
#include "image/ImageTypes.h"

namespace sherpa_onnx::document {

inline so::Value BuildDocumentSectionListJsValue(const std::vector<DocSection>& sections) {
  using so::Value;
  auto list = Value::MakeArray();
  list.Reserve(sections.size());
  for (const auto& section : sections) {
    auto row = Value::MakeMap();
    row.Reserve(section.href.empty() ? 2 : 3);
    row.Set("sectionIndex", Value::Int(section.section_index));
    row.Set("kind", Value::String(section.kind));
    if (!section.href.empty()) row.Set("href", Value::String(section.href));
    list.Push(std::move(row));
  }
  return list;
}

inline so::Value BuildDocumentTextJsValue(const ExtractTextResult& result) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(6);
  out.Set("format", Value::String(result.format));
  out.Set("sectionCount", Value::Int(result.sections.size()));
  out.Set("spatialSpanCount", Value::Int(result.spans.size()));
  out.Set("sections", BuildDocumentSectionListJsValue(result.sections));
  out.Set("imageOnlySections", BuildDocumentSectionListJsValue(result.image_only_sections));
  if (result.structure) out.Set("structure", sherpaonnx::BuildStructureSummary(*result.structure));
  return out;
}

inline so::Value BuildDocumentImagesJsValue(const std::string& format,
                                           const image::ImageBufferInfo& info) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(3);
  out.Set("bufferId", Value::String(info.bufferId));
  out.Set("format", Value::String(format));
  out.Set("frameCount", Value::Int(info.frameCount));
  return out;
}

}  // namespace sherpa_onnx::document
