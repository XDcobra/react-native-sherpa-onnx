#include "../../common/Utf8.h"
#include "DoctrManifest.h"
#include "../OcrManifestJson.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace sherpa_onnx {
namespace ocr {
namespace doctr {
namespace {

void ReadModelShape(const so::JsonValue& config, int& c, int& h, int& w) {
  const auto* shape = config.find("input_shape");
  if (!shape) return;
  if (!shape->isArray()) throw std::runtime_error("DoctrManifest: input_shape must be an array");
  if (shape->array.size() != 3) return;
  if (!shape->array[0].readInt(c) || !shape->array[1].readInt(h) || !shape->array[2].readInt(w)) {
    throw std::runtime_error("DoctrManifest: invalid input_shape dimensions");
  }
}

std::vector<std::string> SplitUtf8Codepoints(const std::string& s) {
  std::vector<std::string> out;
  size_t i = 0;
  while (i < s.size()) {
    const size_t start = i;
    sherpaonnx::Utf8DecodeLenient(s, i);
    out.emplace_back(s, start, i - start);
  }
  return out;
}

}  // namespace

bool DoctrManifest::IsParseq() const {
  return rec_arch.find("parseq") != std::string::npos ||
         rec_arch.find("vitstr") != std::string::npos;
}

bool DoctrManifest::IsCrnn() const {
  return rec_arch.find("crnn") != std::string::npos;
}

DoctrManifest ParseDoctrManifestFile(const std::string& manifest_path) {
  const auto json = ReadManifestJson(manifest_path, "DoctrManifest");
  DoctrManifest m;
  ReadManifestField(json, "family", m.family);
  if (const auto* det = ManifestObject(json, "det")) {
    ReadManifestField(*det, "arch", m.det_arch);
    ReadModelShape(*det, m.det_c, m.det_h, m.det_w);
    ReadManifestField(*det, "mean", m.det_mean);
    ReadManifestField(*det, "std", m.det_std);
  }
  if (const auto* rec = ManifestObject(json, "rec")) {
    ReadManifestField(*rec, "arch", m.rec_arch);
    ReadModelShape(*rec, m.rec_c, m.rec_h, m.rec_w);
    ReadManifestField(*rec, "mean", m.rec_mean);
    ReadManifestField(*rec, "std", m.rec_std);
    std::string vocab;
    ReadManifestField(*rec, "vocab", vocab);
    m.rec_vocab = SplitUtf8Codepoints(vocab);
  }

  if (m.family.empty()) m.family = "doctr";
  if (m.rec_vocab.empty()) {
    throw std::runtime_error("DoctrManifest: rec.vocab is empty in " +
                             manifest_path);
  }
  return m;
}

DoctrManifest ParseDoctrManifest(const std::string& model_dir) {
  return ParseDoctrManifestFile(
      (fs::path(model_dir) / "ocr_manifest.json").string());
}

}  // namespace doctr
}  // namespace ocr
}  // namespace sherpa_onnx
