#include "NemotronParseManifest.h"
#include "../OcrManifestJson.h"

#include <stdexcept>
#include <string>

namespace sherpa_onnx {
namespace ocr {
namespace nemotron_parse {
NemotronParseManifest ParseNemotronParseManifestFile(const std::string& path) {
  const auto json = ReadManifestJson(path, "NemotronParseManifest");
  NemotronParseManifest m;
  ReadManifestField(json, "family", m.family);
  ReadManifestField(json, "id", m.id);
  ReadManifestField(json, "onnx_dtype", m.onnx_dtype);
  if (m.family != "nemotron_parse") {
    throw std::runtime_error("NemotronParseManifest: family must be nemotron_parse, got '" +
                             m.family + "'");
  }
  return m;
}

}  // namespace nemotron_parse
}  // namespace ocr
}  // namespace sherpa_onnx
