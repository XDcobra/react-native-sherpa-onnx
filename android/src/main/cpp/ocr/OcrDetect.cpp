#include "OcrDetect.h"

#include "sherpa-onnx-model-detect.h"

#include <optional>

namespace sherpa_onnx {
namespace ocr {

namespace {

const char* KindToFamily(sherpaonnx::OcrModelKind kind) {
  if (kind == sherpaonnx::OcrModelKind::kUnknown) return "";
  return sherpaonnx::OcrModelKindToLiteral(kind);
}

}  // namespace

OcrDetectResult DetectOcrModel(const std::string& model_dir,
                               const std::string& model_type,
                               const std::string& quantization) {
  OcrDetectResult out;
  if (model_dir.empty()) {
    out.errorCode = "OCR_INVALID_ARGUMENT";
    out.errorMessage = "modelDir is empty";
    return out;
  }

  const std::string requested =
      model_type.empty() ? std::string("auto") : model_type;

  auto native = sherpaonnx::DetectOcrModel(
      std::optional<std::string>(model_dir), std::nullopt, requested,
      quantization);

  for (const auto src : native.detectionSources) {
    out.detectionSources.push_back(sherpaonnx::DetectionSourceToLiteral(src));
  }

  out.paths = native.paths;
  out.hasDet = !out.paths.det.empty();
  out.hasRec = !out.paths.rec.empty();
  out.hasCls = !out.paths.cls.empty();
  out.hasRecYml = !out.paths.rec_dict.empty();
  out.quantization = native.quantization;
  out.sizeTier = native.sizeTier;

  for (const auto& m : native.detectedModels) {
    out.detectedModels.push_back({m.type, m.modelDir});
  }
  for (const auto& row : native.derivedLanguages) {
    out.languages.push_back({row.iso6391Hint, row.id});
  }

  if (native.ok) {
    out.ok = true;
    out.modelType = KindToFamily(native.selectedKind);
    out.family = out.modelType;
    if (out.detectedModels.empty() && !out.modelType.empty()) {
      out.detectedModels.push_back({out.modelType, model_dir});
    }
    return out;
  }

  out.errorCode = "OCR_DETECT_FAILED";
  out.errorMessage =
      native.error.empty()
          ? ("Unrecognized OCR pack layout in " + model_dir)
          : native.error;
  if (native.selectedKind != sherpaonnx::OcrModelKind::kUnknown) {
    out.modelType = KindToFamily(native.selectedKind);
    out.family = out.modelType;
  }
  if (out.detectedModels.empty() && !out.modelType.empty()) {
    out.detectedModels.push_back({out.modelType, model_dir});
  }
  return out;
}

}  // namespace ocr
}  // namespace sherpa_onnx
