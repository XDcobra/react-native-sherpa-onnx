/**
 * The init attempt list of an OCR engine (ort/ProviderLadder.h): one backend per
 * attempt, created for the model family and loaded with the attempt's provider.
 */
#pragma once

#include "OcrBackend.h"
#include "ort/ProviderLadder.h"

#include <functional>
#include <memory>
#include <string>

namespace sherpa_onnx {
namespace ocr {

/** Creates the backend of a model family (CreateOcrBackend; tests pass a fake). */
using OcrBackendFactory = std::function<std::unique_ptr<OcrBackend>(const std::string& family)>;

struct OcrBackendLoad {
  /** The loaded backend; null unless an attempt created it. */
  std::unique_ptr<OcrBackend> backend;
  /** Every attempt (ReportJson() is the init's provider report). */
  ProviderLadderResult ladder;
};

/**
 * Tries the caller's providers (`options.provider`, the encoded request) in order.
 * A backend whose load failed is released before the next attempt, and before an
 * out-of-memory failure ends the list, so nothing half-loaded is left behind.
 * Never throws for a failed attempt: the result says what happened.
 */
OcrBackendLoad LoadOcrBackend(const std::string& family, const std::string& model_dir,
                              const OcrLoadOptions& options, const OcrBackendFactory& create);

}  // namespace ocr
}  // namespace sherpa_onnx
