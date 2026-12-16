#include "DocVlmManifest.h"
#include "../OcrManifestJson.h"

#include <algorithm>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace sherpa_onnx {
namespace ocr {
namespace doc_vlm {
namespace {

void RequireEq(const std::string& field, const std::string& got, const char* expect) {
  if (got != expect) {
    throw std::runtime_error("DocVlmManifest: " + field + " must be " + expect +
                             ", got " + got);
  }
}

void RequireEqInt(const std::string& field, int got, int expect) {
  if (got != expect) {
    throw std::runtime_error("DocVlmManifest: " + field + " must be " +
                             std::to_string(expect) + ", got " + std::to_string(got));
  }
}

}  // namespace

DocVlmManifest ParseDocVlmManifestFile(const std::string& manifest_path) {
  const auto json = ReadManifestJson(manifest_path, "DocVlmManifest");

  DocVlmManifest m;
  ReadManifestField(json, "family", m.family);
  ReadManifestField(json, "arch", m.arch);
  ReadManifestField(json, "onnx_dtype", m.onnx_dtype);
  if (const auto* vision = ManifestObject(json, "vision")) {
    ReadManifestField(*vision, "image_size", m.image_size);
    ReadManifestField(*vision, "patch_size", m.patch_size);
    ReadManifestField(*vision, "scale_factor", m.scale_factor);
    ReadManifestField(*vision, "image_seq_len", m.image_seq_len);
    ReadManifestField(*vision, "mean", m.mean);
    ReadManifestField(*vision, "std", m.std);
    ReadManifestField(*vision, "rescale_factor", m.rescale_factor);
    ReadManifestField(*vision, "size_longest_edge", m.size_longest_edge);
    ReadManifestField(*vision, "max_image_size_longest_edge", m.max_image_size_longest_edge);
    ReadManifestField(*vision, "do_image_splitting", m.do_image_splitting);
  }
  if (const auto* text = ManifestObject(json, "text")) {
    ReadManifestField(*text, "hidden_size", m.hidden_size);
    ReadManifestField(*text, "num_hidden_layers", m.num_hidden_layers);
    ReadManifestField(*text, "num_key_value_heads", m.num_key_value_heads);
    ReadManifestField(*text, "head_dim", m.head_dim);
    ReadManifestField(*text, "vocab_size", m.vocab_size);
    ReadManifestField(*text, "max_position_embeddings", m.max_position_embeddings);
  }
  if (const auto* special_tokens = ManifestObject(json, "special_tokens")) {
    ReadManifestField(*special_tokens, "bos_token_id", m.bos_token_id);
    ReadManifestField(*special_tokens, "eos_token_id", m.eos_token_id);
    ReadManifestField(*special_tokens, "image_token_id", m.image_token_id);
    ReadManifestField(*special_tokens, "bos_token", m.bos_token);
    ReadManifestField(*special_tokens, "eos_token", m.eos_token);
    ReadManifestField(*special_tokens, "image_token", m.image_token);
  }

  RequireEq("family", m.family, "doc_vlm");
  RequireEq("arch", m.arch, "idefics3");
  if (m.onnx_dtype != "fp32" && m.onnx_dtype != "q8" && m.onnx_dtype != "fp16" &&
      m.onnx_dtype != "q4f16") {
    throw std::runtime_error(
        "DocVlmManifest: onnx_dtype must be fp32, q8, fp16, or q4f16");
  }
  RequireEqInt("vision.image_size", m.image_size, 512);
  RequireEqInt("vision.image_seq_len", m.image_seq_len, 64);
  RequireEqInt("text.hidden_size", m.hidden_size, 576);
  RequireEqInt("text.num_hidden_layers", m.num_hidden_layers, 30);
  RequireEqInt("text.vocab_size", m.vocab_size, 100352);
  if (!m.do_image_splitting) {
    throw std::runtime_error("DocVlmManifest: vision.do_image_splitting must be true");
  }
  if (m.rescale_factor <= 0.f) {
    throw std::runtime_error("DocVlmManifest: vision.rescale_factor must be positive");
  }
  for (int i = 0; i < 3; ++i) {
    if (m.std[i] == 0.f) {
      throw std::runtime_error("DocVlmManifest: vision.std must be non-zero");
    }
  }
  if (m.size_longest_edge <= 0 || m.max_image_size_longest_edge <= 0 ||
      m.num_key_value_heads <= 0 || m.head_dim <= 0 || m.max_position_embeddings <= 0) {
    throw std::runtime_error("DocVlmManifest: missing vision or text shape fields");
  }
  return m;
}

DocVlmManifest ParseDocVlmManifest(const std::string& model_dir) {
  return ParseDocVlmManifestFile(
      (fs::path(model_dir) / "ocr_manifest.json").string());
}

}  // namespace doc_vlm
}  // namespace ocr
}  // namespace sherpa_onnx
