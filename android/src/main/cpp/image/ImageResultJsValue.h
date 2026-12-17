#pragma once

#include "ImageFrameEncoder.h"
#include "ImageTypes.h"
#include "common/SoValue.h"

namespace sherpa_onnx::image {

inline so::Value BuildImageBufferInfoJsValue(const ImageBufferInfo& info) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Reserve(info.kind == ImageBufferKind::Live ? 9 : 6);
  out.Set("bufferId", Value::String(info.bufferId));
  out.Set("kind", Value::String(BufferKindName(info.kind)));
  out.Set("state", Value::String(BufferStateName(info.state)));
  out.Set("frameCount", Value::Int(info.frameCount));
  out.Set("totalBytes", Value::Int(info.totalBytes));
  out.Set("storageKind", Value::String(StorageKindName(info.storageKind)));
  if (info.kind == ImageBufferKind::Live) {
    out.Set("totalFramesWritten", Value::Int(info.totalFramesWritten));
    out.Set("ringEvictedFrames", Value::Int(info.ringEvictedFrames));
    out.Set("hasActiveSpool", Value::Bool(info.hasActiveSpool));
  }
  return out;
}

inline so::Value BuildImageFrameInfoJsValue(const ImageFrameInfo& info) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Set("index", Value::Int(info.index));
  out.Set("width", Value::Int(info.width));
  out.Set("height", Value::Int(info.height));
  out.Set("byteSize", Value::Int(info.byteSize));
  out.Set("storageKind", Value::String(StorageKindName(info.storageKind)));
  if (info.expectedWidth > 0 && info.expectedHeight > 0) {
    out.Set("expectedWidth", Value::Int(info.expectedWidth));
    out.Set("expectedHeight", Value::Int(info.expectedHeight));
  }
  if (info.pageNumber > 0) out.Set("pageNumber", Value::Int(info.pageNumber));
  if (info.dpi > 0) out.Set("dpi", Value::Int(info.dpi));
  if (info.sectionIndex >= 0) out.Set("sectionIndex", Value::Int(info.sectionIndex));
  if (!info.href.empty()) out.Set("href", Value::String(info.href));
  if (!info.sourceVideoBufferId.empty()) {
    out.Set("sourceVideoBufferId", Value::String(info.sourceVideoBufferId));
    out.Set("sourcePtsUs", Value::Int(info.sourcePtsUs));
    out.Set("sourceFrameIndex", Value::Int(info.sourceFrameIndex));
  }
  if (!info.decoderProvider.empty()) {
    out.Set("decoderProvider", Value::String(info.decoderProvider));
    out.Set("decoderTier", Value::String(info.decoderTier));
    out.Set("decoderOrigin", Value::String(info.decoderOrigin));
  }
  return out;
}

inline so::Value BuildImageProbeJsValue(DecodeFormat format, int width, int height) {
  using so::Value;
  const char* name = DecodeFormatName(format);
  auto out = Value::MakeMap();
  out.Reserve(4);
  out.Set("inputFormatName", Value::String(name));
  out.Set("codecName", Value::String(name));
  out.Set("codedWidth", Value::Int(width));
  out.Set("codedHeight", Value::Int(height));
  return out;
}

inline so::Value BuildImageExportJsValue(const ExportResult& result, std::string kind,
                                        std::string path) {
  using so::Value;
  auto out = Value::MakeMap();
  out.Set("outputKind", Value::String(std::move(kind)));
  out.Set("outputPath", Value::String(std::move(path)));
  if (!result.codecProvider.empty()) out.Set("codecProvider", Value::String(result.codecProvider));
  if (!result.codecTier.empty()) out.Set("codecTier", Value::String(result.codecTier));
  if (!result.codecOrigin.empty()) out.Set("codecOrigin", Value::String(result.codecOrigin));
  return out;
}

}  // namespace sherpa_onnx::image
