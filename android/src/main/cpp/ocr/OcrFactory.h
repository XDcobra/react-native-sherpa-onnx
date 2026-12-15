#pragma once

#include "OcrBackend.h"

#include <memory>
#include <string>

namespace sherpa_onnx {
namespace ocr {

/**
 * The canonical family string of a modelType (the OCR rows of the model kind table: trimmed,
 * case-insensitive, aliases included), or "auto" for an empty / "auto" input.
 * Throws std::invalid_argument for an unknown type.
 */
std::string ResolveOcrFamily(const std::string& model_type);

/**
 * Create a backend for modelType (any input ResolveOcrFamily accepts).
 * "auto" constructs PpocrBackend (detect resolves auto before this call).
 * Throws std::invalid_argument for unknown families.
 */
std::unique_ptr<OcrBackend> CreateOcrBackend(const std::string& model_type);

}  // namespace ocr
}  // namespace sherpa_onnx
