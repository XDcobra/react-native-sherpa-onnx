#pragma once

#include "PdfTypes.h"
#include "common/Utf8.h"
#include "document/DocStructureJsValue.h"
#include "image/ImageResultJsValue.h"

namespace sherpa_onnx::pdf {

inline so::Value BuildPdfTextLayerJsValue(const PdfTextLayerResult& result) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(5);
  out.Set("pageCount", Value::Int(result.page_count));
  out.Set("pagesWithText", Value::Int(result.pages_with_text));
  out.Set("utf16Length", Value::Int(sherpaonnx::Utf16Length(result.text)));
  out.Set("spatialSpanCount", Value::Int(result.spans.size()));
  if (result.structure) out.Set("structure", sherpaonnx::BuildStructureSummary(*result.structure));
  return out;
}

inline so::Value BuildPdfRasterJsValue(const image::ImageBufferInfo& info, int pageCount) {
  auto out = image::BuildImageBufferInfoJsValue(info);
  out.Set("pageCount", so::Value::Int(pageCount));
  return out;
}

}  // namespace sherpa_onnx::pdf
