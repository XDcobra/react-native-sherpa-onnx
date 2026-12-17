/**
 * OcrEngineConfig.h
 *
 * The resolved config an OcrEngine loads from (ResolveOcrInit in sherpa-onnx-ocr-init.h fills it)
 * and what the init reports back. Header-only and free of the engine, the backends and the image
 * registry, so the host tests of the Resolve cover it.
 */

#ifndef SHERPA_ONNX_OCR_ENGINE_CONFIG_H
#define SHERPA_ONNX_OCR_ENGINE_CONFIG_H

#include "OcrTypes.h"
#include "ort/ProviderAttemptInfo.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"

#include <string>
#include <vector>

namespace sherpa_onnx {
namespace ocr {

/**
 * The resolved engine config: the load options (rows, quantization, the model files) plus the
 * canonical family and the folder the backend joins relative names to. OcrEngine::Initialize checks
 * its invariants and rejects a config that breaks one; the only clamp left is the last-line safety
 * net of SanitizeOcrLoadOptions for a caller that builds a config itself.
 */
struct OcrEngineConfig : OcrLoadOptions {
  /** The canonical family ("ppocr", "doctr", "doc_vlm", "nemotron_parse", "paddleocr_vl"). */
  std::string modelType;
  /** Folder of the pack; for a custom init without a modelDir, the folder of its paths. */
  std::string modelDir;
  std::vector<sherpaonnx::DetectedModel> detectedModels;
};

/** What OcrEngine::Initialize reports (the bridge reads the provider fields from here). */
struct OcrInitializeResult {
  bool success = false;
  /** The execution provider that runs: the bare name of the attempt that created the engine. */
  std::string executionProvider = "cpu";
  /** The engine failed with a C++ std::bad_alloc (map to OCR_OUT_OF_MEMORY). */
  bool outOfMemory = false;
  /** Every provider attempt failed and the last one was not cpu (OCR_PROVIDER_FAILED). */
  bool providerFailed = false;
  std::string error;
  /** The attempt report of this init (ProviderLadderResult::ReportJson); "" before the attempt list. */
  std::string providerReport;
  std::vector<ProviderAttemptInfo> providerAttempts;
};

/**
 * Last line of safety for a caller that builds a config without ResolveOcrInit (ResolveOcrInit
 * already gives a count below 1 its default): a thread count or detector side below 1 takes the
 * default. Nothing else is clamped.
 */
inline void SanitizeOcrLoadOptions(OcrLoadOptions& options) {
  options.num_threads = options.num_threads > 0 ? options.num_threads : sherpaonnx::OcrInitDefaults::kNumThreads;
  options.max_side_len =
      options.max_side_len > 0 ? options.max_side_len : sherpaonnx::OcrInitDefaults::kMaxSideLen;
}

/**
 * True when `config` holds every invariant the engine relies on (a concrete family, a thread
 * count and side length of at least 1, a provider, non-negative VLM caps, a model folder or
 * model files); else false with `*error` naming the broken one.
 */
inline bool OcrEngineConfigInvariants(const OcrEngineConfig& config, std::string* error) {
  const char* broken = nullptr;
  if (sherpaonnx::ParseOcrModelType(config.modelType) == sherpaonnx::OcrModelKind::kUnknown) {
    broken = "a concrete modelType";
  } else if (config.num_threads < 1) {
    broken = "num_threads >= 1";
  } else if (config.max_side_len < 1) {
    broken = "max_side_len >= 1";
  } else if (config.max_new_tokens < 0 || config.max_pixels < 0) {
    broken = "maxNewTokens and maxPixels >= 0";
  } else if (config.provider.empty()) {
    broken = "a provider";
  } else if (config.modelDir.empty() && sherpaonnx::OcrModelPathsToStringMap(config.paths).empty()) {
    broken = "a model folder or model paths";
  }
  if (broken != nullptr) {
    *error = std::string("OCR engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

}  // namespace ocr
}  // namespace sherpa_onnx

#endif  // SHERPA_ONNX_OCR_ENGINE_CONFIG_H
