#include "OcrFactory.h"

#include "doc_vlm/DocVlmBackend.h"
#include "doctr/DoctrBackend.h"
#include "nemotron_parse/NemotronParseBackend.h"
#include "paddleocr_vl/PaddleocrVlBackend.h"
#include "ppocr/PpocrBackend.h"

#include "sherpa-onnx-model-detect.h"

#include <stdexcept>

namespace sherpa_onnx {
namespace ocr {

std::string ResolveOcrFamily(const std::string& model_type) {
  const sherpaonnx::OcrModelKind kind = sherpaonnx::ParseOcrModelType(model_type);
  if (kind != sherpaonnx::OcrModelKind::kUnknown) return sherpaonnx::OcrModelKindToString(kind);
  if (sherpaonnx::model_kinds::NormalizeKindString(model_type).empty() ||
      sherpaonnx::model_kinds::NormalizeKindString(model_type) == "auto") {
    return "auto";
  }
  throw std::invalid_argument(
      "Unknown OCR modelType/backend '" + model_type +
      "'. Supported in this build: ppocr, doctr, doc_vlm, nemotron_parse, paddleocr_vl "
      "(case-insensitive, with the aliases of the model kind table; auto → ppocr when passed "
      "straight to CreateOcrBackend).");
}

std::unique_ptr<OcrBackend> CreateOcrBackend(const std::string& model_type) {
  switch (sherpaonnx::ParseOcrModelType(ResolveOcrFamily(model_type))) {
    case sherpaonnx::OcrModelKind::kDoctr:
      return std::make_unique<doctr::DoctrBackend>();
    case sherpaonnx::OcrModelKind::kDocVlm:
      return std::make_unique<doc_vlm::DocVlmBackend>();
    case sherpaonnx::OcrModelKind::kNemotronParse:
      return std::make_unique<nemotron_parse::NemotronParseBackend>();
    case sherpaonnx::OcrModelKind::kPaddleocrVl:
      return std::make_unique<paddleocr_vl::PaddleocrVlBackend>();
    case sherpaonnx::OcrModelKind::kPpocr:
    case sherpaonnx::OcrModelKind::kUnknown:  // "auto"
      return std::make_unique<ppocr::PpocrBackend>();
  }
  return std::make_unique<ppocr::PpocrBackend>();
}

}  // namespace ocr
}  // namespace sherpa_onnx
