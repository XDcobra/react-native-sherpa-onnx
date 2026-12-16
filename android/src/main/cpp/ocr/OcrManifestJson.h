#pragma once

#include "../common/SoJson.h"

#include <array>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace sherpa_onnx::ocr {

inline so::JsonValue ReadManifestJson(const std::string& path, const std::string& name) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error(name + ": cannot open " + path);
  std::ostringstream text;
  text << in.rdbuf();
  auto parsed = so::ParseJson(text.str());
  if (!parsed.ok || !parsed.value.isObject()) {
    throw std::runtime_error(name + ": " +
                             (parsed.ok ? "expected top-level object" : parsed.message()));
  }
  return std::move(parsed.value);
}

inline void ReadManifestField(const so::JsonValue& object, const std::string& key,
                              std::string& out) {
  if (const auto* value = object.find(key)) {
    if (!value->isString()) throw std::runtime_error("OCR manifest: expected string for " + key);
    out = value->string;
  }
}

inline void ReadManifestField(const so::JsonValue& object, const std::string& key, int& out) {
  if (const auto* value = object.find(key); value && !value->readInt(out)) {
    throw std::runtime_error("OCR manifest: invalid number for " + key);
  }
}

inline void ReadManifestField(const so::JsonValue& object, const std::string& key, bool& out) {
  if (const auto* value = object.find(key)) {
    if (!value->isBool()) throw std::runtime_error("OCR manifest: expected boolean for " + key);
    out = value->boolean;
  }
}

inline void ReadManifestField(const so::JsonValue& object, const std::string& key, float& out) {
  if (const auto* value = object.find(key)) {
    if (!value->isNumber()) throw std::runtime_error("OCR manifest: expected number for " + key);
    out = static_cast<float>(value->number);
  }
}

inline void ReadManifestField(const so::JsonValue& object, const std::string& key,
                              std::array<float, 3>& out) {
  if (const auto* value = object.find(key)) {
    if (!value->isArray()) throw std::runtime_error("OCR manifest: expected array for " + key);
    for (size_t i = 0; i < value->array.size(); ++i) {
      if (!value->array[i].isNumber()) {
        throw std::runtime_error("OCR manifest: expected number in " + key);
      }
      if (i < out.size()) out[i] = static_cast<float>(value->array[i].number);
    }
  }
}

inline const so::JsonValue* ManifestObject(const so::JsonValue& object, const std::string& key) {
  const auto* value = object.find(key);
  if (value && !value->isObject()) throw std::runtime_error("OCR manifest: expected object for " + key);
  return value;
}

}  // namespace sherpa_onnx::ocr
