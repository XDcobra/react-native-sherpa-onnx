#include "PaddleocrVlManifest.h"
#include "../OcrManifestJson.h"

#include <stdexcept>
#include <string>

namespace sherpa_onnx {
namespace ocr {
namespace paddleocr_vl {
PaddleocrVlManifest ParsePaddleocrVlManifestFile(const std::string& path) {
  const auto json = ReadManifestJson(path, "PaddleocrVlManifest");
  PaddleocrVlManifest m;
  ReadManifestField(json, "family", m.family);
  ReadManifestField(json, "id", m.id);
  ReadManifestField(json, "onnx_dtype", m.onnx_dtype);
  if (m.family != "paddleocr_vl") {
    throw std::runtime_error("PaddleocrVlManifest: family must be paddleocr_vl, got '" +
                             m.family + "'");
  }
  // Optional files map (best-effort; Load still uses canonical names).
  if (const auto* files = json.find("files"); files && files->isObject()) {
    for (auto [key, field] : {std::pair{"vision_encoder", &m.vision_encoder},
                              {"embedding", &m.embedding}, {"decoder", &m.decoder},
                              {"tokenizer", &m.tokenizer}}) {
      if (const auto* value = files->find(key); value && value->isString()) *field = value->string;
    }
  }
  return m;
}

}  // namespace paddleocr_vl
}  // namespace ocr
}  // namespace sherpa_onnx
