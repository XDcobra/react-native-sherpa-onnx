#ifndef SHERPA_ONNX_MODEL_DETECT_UNIFIED_H
#define SHERPA_ONNX_MODEL_DETECT_UNIFIED_H

#include "sherpa-onnx-common.h"
#include "sherpa-onnx-model-detect.h"
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {

struct UnifiedModelDetectInput {
    std::optional<std::string> model_dir;
    std::optional<std::string> asset_name;
    std::string quantization;
};

struct UnifiedModelDetectResult {
    bool matched = false;
    std::string category;
    bool success = false;
    std::string modelType;
    std::vector<PublicLanguageRow> languages;
    std::string quantization;
    std::string sizeTier;
    bool isStreaming = false;
    bool isHardwareSpecificUnsupported = false;
    std::vector<DetectedModel> detectedModels;
    std::vector<std::string> detectionSources;
    std::map<std::string, std::string> paths;
    /** QNN pack facts read from the files (STT only; see SttDetectResult::qnn). */
    std::map<std::string, std::string> qnn;
    std::string error;
};

/**
 * Run TTS→KWS→AudioTagging→STT→VAD→Punctuation→… detectors; first hit wins.
 * Pass at least one of model_dir or asset_name (via UnifiedModelDetectInput).
 */
UnifiedModelDetectResult DetectModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& quantization = "");

std::vector<UnifiedModelDetectResult> DetectModelsBatch(
    const std::vector<UnifiedModelDetectInput>& inputs);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_MODEL_DETECT_UNIFIED_H
