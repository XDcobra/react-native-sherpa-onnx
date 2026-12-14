#include "sherpa-onnx-vad-init.h"

#include "init/SoInitRequest.h"
#include "init/SoRequiredPaths.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-vad.h"
#include "sherpa-onnx-vad-init-defaults.h"

#include <map>
#include <optional>
#include <string>

namespace sherpaonnx {

bool ResolveVadInit(const OptionMap& options, const OptionMap& modelPaths, VadInitResolved* out,
                    std::string* error) {
  std::string err;
  auto fail = [&](const std::string& message) {
    if (error) *error = message;
    return false;
  };

  SoInitRequest envelope;
  VadInitRequest request;
  if (!ParseSoInitRequest(options, modelPaths, &envelope, &err) ||
      !ParseVadInitRequest(options, &request, &err)) {
    return fail(err);
  }

  VadModelKind kind = VadModelKind::kUnknown;
  std::string modelPath;
  if (envelope.isCustom()) {
    if (!envelope.modelType.has_value() || model_kinds::IsAutoModelType(*envelope.modelType)) {
      return fail("custom init requires a concrete modelType");
    }
    kind = ParseVadModelType(*envelope.modelType);
    if (kind == VadModelKind::kUnknown) {
      return fail("modelType must be silero_vad or ten_vad");
    }
    if (envelope.modelPaths.empty()) {
      return fail("custom init requires modelPaths");
    }
    VadModelPaths paths;
    FillVadModelPathsFromStringMap(envelope.modelPaths, paths);
    const VadValidationResult validation = ValidateVadPaths(kind, paths, "custom");
    if (!validation.ok) return fail(validation.error);
    modelPath = paths.model;
  } else {
    if (!envelope.modelDir.has_value()) {
      return fail("auto init requires modelDir");
    }
    const VadDetectResult detect =
        DetectVadModel(envelope.modelDir, std::nullopt, envelope.modelType.value_or("auto"),
                       envelope.quantization.value_or(""));
    if (!detect.ok) {
      return fail(detect.error.empty() ? "Failed to detect VAD model" : detect.error);
    }
    kind = detect.selectedKind;
    if (kind == VadModelKind::kUnknown) {
      return fail("Unsupported VAD model type");
    }
    if (detect.paths.model.empty()) {
      // A detected model without a model file is never loaded from the directory itself.
      return fail(FormatMissingRequiredKeys(std::string("VAD ") + VadModelKindDisplayName(kind),
                                            *envelope.modelDir, {"model"}));
    }
    modelPath = detect.paths.model;
  }

  VadInitSettings settings;
  if (!ResolveVadInitSettings(request, kind == VadModelKind::kTenVad, &settings, &err)) {
    return fail(err);
  }

  VadEngineConfig config;
  config.modelType = VadModelKindToString(kind);
  config.modelPath = std::move(modelPath);
  config.sampleRate = settings.sampleRate;
  config.numThreads = settings.numThreads;
  config.provider = std::move(settings.provider);
  config.debug = settings.debug;
  config.scoreThreshold = settings.scoreThreshold;
  config.minSilenceDurationMs = settings.minSilenceDurationMs;
  config.minSpeechDurationMs = settings.minSpeechDurationMs;
  config.maxSpeechDurationMs = settings.maxSpeechDurationMs;
  config.windowSize = settings.windowSize;
  config.bufferSizeSeconds = VadInitDefaults::kBufferSizeSeconds;
  out->config = std::move(config);
  return true;
}

}  // namespace sherpaonnx
