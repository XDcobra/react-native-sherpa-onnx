#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "onnx-model-metadata.h"
#include "sherpa-onnx-catalog-metadata.h"
#include "sherpa-onnx-enhancement-catalog-metadata.h"
#include "sherpa-onnx-enhancement-online-guard.h"
#include "sherpa-onnx-validate-enhancement.h"

#include <optional>
#include <string>
#include <vector>
#include <algorithm>

namespace {

using namespace sherpaonnx::model_detect;
using sherpaonnx::enhancement::online_guard::IsStreamingCandidate;
using sherpaonnx::enhancement::online_guard::LooksLikeAbsolutePath;
using sherpaonnx::enhancement::online_guard::RunOnlineCompatibilityGuard;

void AppendUniqueDetectionSource(
    std::vector<sherpaonnx::DetectionSource>& out,
    sherpaonnx::DetectionSource s
) {
    if (std::find(out.begin(), out.end(), s) == out.end()) {
        out.push_back(s);
    }
}

std::vector<sherpaonnx::EnhancementModelKind> GetKindsFromDirNameEnhancement(
    const std::string& modelDir
) {
    std::vector<sherpaonnx::EnhancementModelKind> out;
    std::string lower = ToLower(sherpaonnx::model_detect::DirLeafName(modelDir));

    auto add = [&out](sherpaonnx::EnhancementModelKind k) {
        if (std::find(out.begin(), out.end(), k) == out.end()) {
            out.push_back(k);
        }
    };

    if (lower.find("gtcrn") != std::string::npos) {
        add(sherpaonnx::EnhancementModelKind::kGtcrn);
    }
    if (lower.find("dpdfnet") != std::string::npos || lower.find("dpcrn") != std::string::npos) {
        add(sherpaonnx::EnhancementModelKind::kDpdfNet);
    }
    if (lower.find("voxlock") != std::string::npos) {
        add(sherpaonnx::EnhancementModelKind::kVoxLock);
    }
    return out;
}

sherpaonnx::EnhancementDetectResult DetectEnhancementModelFromFiles(
    const std::vector<FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization = ""
) {
    sherpaonnx::EnhancementDetectResult result;

    const std::string requestedModelType = sherpaonnx::model_kinds::AutoOrModelType(modelType);

    if (files.empty()) {
        AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kNameOnly);
        std::vector<sherpaonnx::EnhancementModelKind> nameKinds =
            GetKindsFromDirNameEnhancement(modelDir);
        for (sherpaonnx::EnhancementModelKind k : nameKinds) {
            result.detectedModels.push_back({sherpaonnx::EnhancementModelKindToString(k), modelDir});
        }
        static constexpr const char* kNameOnlyErr =
            "Enhancement: heuristic name-only detection cannot validate model files; run filesystem-backed detection for full validation and streaming guard checks.";
        if (requestedModelType != "auto") {
            sherpaonnx::EnhancementModelKind selected = sherpaonnx::ParseEnhancementModelType(requestedModelType);
            if (selected == sherpaonnx::EnhancementModelKind::kUnknown) {
                result.error = "Enhancement: unknown model type: " + requestedModelType;
                return result;
            }
            AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kExplicitModelType);
            result.selectedKind = selected;
            result.isStreaming = IsStreamingCandidate(selected);
            result.detectedModels.clear();
            result.detectedModels.push_back({sherpaonnx::EnhancementModelKindToString(selected), modelDir});
            result.ok = false;
            result.error = kNameOnlyErr;
            return result;
        }
        if (nameKinds.empty()) {
            result.error = "Enhancement: no model type inferred from directory name (name-only mode).";
            return result;
        }
        result.selectedKind = nameKinds[0];
        result.isStreaming = IsStreamingCandidate(result.selectedKind);
        AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kDirName);
        result.ok = false;
        result.error = kNameOnlyErr;
        return result;
    }

    AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kFileListing);

    std::string gtcrnModel =
        FindOnnxByAnyToken(files, {"gtcrn"}, quantization);
    std::string dpdfnetModel =
        FindOnnxByAnyToken(files, {"dpdfnet"}, quantization);
    std::string enrollModel =
        FindOnnxByAnyToken(files, {"voxlock_enroll", "enroll"}, quantization);
    std::string chunkModel =
        FindOnnxByAnyToken(files, {"voxlock_chunk", "chunk"}, quantization);
    const bool hasVoxLockPair = !enrollModel.empty() && !chunkModel.empty();

    std::string genericModel =
        FindOnnxByAnyToken(files, {"model"}, quantization);
    if (genericModel.empty()) {
        std::vector<std::string> onnxPaths;
        std::vector<std::string> onnxNames;
        for (const auto& f : files) {
            bool isOnnx = (f.nameLower.size() > 5 && f.nameLower.substr(f.nameLower.size() - 5) == ".onnx") ||
                          (f.nameLower.size() > 4 && f.nameLower.substr(f.nameLower.size() - 4) == ".ort");
            if (isOnnx) {
                onnxPaths.push_back(f.path);
                onnxNames.push_back(f.nameLower);
            }
        }
        // A single model of the requested variant, else a single model of the pack.
        const std::vector<size_t> preferred = PreferQuantizedIndices(onnxNames, quantization);
        if (preferred.size() == 1) {
            genericModel = onnxPaths[preferred[0]];
        }
    }

    if (!gtcrnModel.empty()) {
        result.detectedModels.push_back({sherpaonnx::EnhancementModelKindToString(sherpaonnx::EnhancementModelKind::kGtcrn), modelDir});
    }
    if (!dpdfnetModel.empty()) {
        result.detectedModels.push_back({sherpaonnx::EnhancementModelKindToString(sherpaonnx::EnhancementModelKind::kDpdfNet), modelDir});
    }
    if (hasVoxLockPair || !enrollModel.empty() || !chunkModel.empty()) {
        result.detectedModels.push_back({sherpaonnx::EnhancementModelKindToString(sherpaonnx::EnhancementModelKind::kVoxLock), modelDir});
    }

    sherpaonnx::EnhancementModelKind selected = sherpaonnx::EnhancementModelKind::kUnknown;
    if (requestedModelType == "auto") {
        std::vector<sherpaonnx::EnhancementModelKind> nameKinds =
            GetKindsFromDirNameEnhancement(modelDir);
        bool selectedFromDir = false;
        if (!nameKinds.empty()) {
            for (const auto kind : nameKinds) {
                if (kind == sherpaonnx::EnhancementModelKind::kVoxLock && hasVoxLockPair) {
                    selected = kind;
                    selectedFromDir = true;
                    break;
                }
                if (kind == sherpaonnx::EnhancementModelKind::kGtcrn && (!gtcrnModel.empty() || !genericModel.empty())) {
                    selected = kind;
                    if (gtcrnModel.empty()) gtcrnModel = genericModel;
                    selectedFromDir = true;
                    break;
                }
                if (kind == sherpaonnx::EnhancementModelKind::kDpdfNet && (!dpdfnetModel.empty() || !genericModel.empty())) {
                    selected = kind;
                    if (dpdfnetModel.empty()) dpdfnetModel = genericModel;
                    selectedFromDir = true;
                    break;
                }
            }
        }
        if (selectedFromDir) {
            AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kDirName);
        } else if (!gtcrnModel.empty()) {
            selected = sherpaonnx::EnhancementModelKind::kGtcrn;
            AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kFallbackOrder);
        } else if (!dpdfnetModel.empty()) {
            selected = sherpaonnx::EnhancementModelKind::kDpdfNet;
            AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kFallbackOrder);
        } else if (hasVoxLockPair) {
            selected = sherpaonnx::EnhancementModelKind::kVoxLock;
            AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kFallbackOrder);
        } else if (!genericModel.empty()) {
            // A bare model.onnx / single .onnx is claimed only when its metadata says which
            // enhancement model it is; any other single ONNX file (ASR, speaker, ...) is not.
            sherpaonnx::model_detect::OnnxMetadataCache metadata;
            const auto& props = metadata.Props(genericModel);
            const auto it = props.find("model_type");
            const auto metaKind = it == props.end()
                ? sherpaonnx::EnhancementModelKind::kUnknown
                : sherpaonnx::ParseEnhancementModelType(it->second);
            if (metaKind == sherpaonnx::EnhancementModelKind::kGtcrn) {
                selected = metaKind;
                gtcrnModel = genericModel;
            } else if (metaKind == sherpaonnx::EnhancementModelKind::kDpdfNet) {
                selected = metaKind;
                dpdfnetModel = genericModel;
            }
            if (selected != sherpaonnx::EnhancementModelKind::kUnknown) {
                AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kFallbackOrder);
            }
        }
    } else {
        selected = sherpaonnx::ParseEnhancementModelType(requestedModelType);
        if (selected == sherpaonnx::EnhancementModelKind::kUnknown) {
            result.error = "Enhancement: unknown model type: " + requestedModelType;
            return result;
        }
        if (selected == sherpaonnx::EnhancementModelKind::kGtcrn && gtcrnModel.empty()) {
            gtcrnModel = genericModel;
        } else if (selected == sherpaonnx::EnhancementModelKind::kDpdfNet && dpdfnetModel.empty()) {
            dpdfnetModel = genericModel;
        }
        AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kExplicitModelType);
    }

    result.selectedKind = selected;

    switch (selected) {
        case sherpaonnx::EnhancementModelKind::kGtcrn:
            result.paths.model = gtcrnModel;
            break;
        case sherpaonnx::EnhancementModelKind::kDpdfNet:
            result.paths.model = dpdfnetModel;
            break;
        case sherpaonnx::EnhancementModelKind::kVoxLock:
            result.paths.enrollModel = enrollModel;
            result.paths.chunkModel = chunkModel;
            break;
        default:
            result.error = "Enhancement: no compatible model type detected in " +
                           modelDir;
            return result;
    }

    auto validation =
        sherpaonnx::ValidateEnhancementPaths(selected, result.paths, modelDir);
    if (!validation.ok) {
        result.isStreaming = false;
        result.error = validation.error;
        return result;
    }

    result.isStreaming = IsStreamingCandidate(selected);
    if (result.isStreaming) {
        if (FileExists(result.paths.model)) {
            const auto guard = RunOnlineCompatibilityGuard(selected, result.paths.model);
            if (!guard.passed) {
                result.isStreaming = false;
                result.error = "Enhancement: online compatibility guard failed for " +
                               std::string(sherpaonnx::EnhancementModelKindToString(selected)) +
                               " model '" + result.paths.model + "': " +
                               (guard.error.empty() ? "unknown reason" : guard.error);
                return result;
            }
        } else if (LooksLikeAbsolutePath(result.paths.model)) {
            result.isStreaming = false;
            result.error = "Enhancement: resolved model file does not exist: " +
                           result.paths.model;
            return result;
        }
    }

    if ((result.quantization.empty() || result.quantization == "unknown")) {
        const std::string quantSource =
            !result.paths.chunkModel.empty() ? result.paths.chunkModel : result.paths.model;
        if (!quantSource.empty()) {
            std::string fileQuant = sherpaonnx::DeriveQuantization(
                sherpaonnx::model_detect::BaseName(quantSource));
            if (fileQuant != "unknown") {
                result.quantization = fileQuant;
            }
        }
    }

    result.ok = true;
    return result;
}

} // namespace

namespace sherpaonnx {

using namespace model_detect;

EnhancementDetectResult DetectEnhancementModel(
    const std::optional<std::string>& model_dir_opt,
    const std::optional<std::string>& asset_name_opt,
    const std::string& modelType,
    const std::string& quantization
) {
    EnhancementDetectResult result;

    const bool has_dir = model_dir_opt && !model_dir_opt->empty();
    const bool has_asset = asset_name_opt && !asset_name_opt->empty();
    const std::string requestedModelType = sherpaonnx::model_kinds::AutoOrModelType(modelType);

    if (!has_dir && !has_asset) {
        result.error = "Enhancement: modelDir and assetName are both empty";
        return result;
    }

    if (!has_dir && has_asset) {
        const std::string& assetName = *asset_name_opt;
        const std::string syntheticDir = std::string("m/") + assetName;
        result = DetectEnhancementModelFromFiles({}, syntheticDir, requestedModelType, quantization);
        FillEnhancementDerivedCatalogMetadata(result, assetName);
        return result;
    }

    const std::string& modelDir = *model_dir_opt;

    if (modelDir.empty()) {
        result.error = "Enhancement: model directory is empty";
        return result;
    }
    if (!FileExists(modelDir) || !IsDirectory(modelDir)) {
        result.error =
            "Enhancement: model directory does not exist or is not a directory: " +
            modelDir;
        return result;
    }

    const std::vector<model_detect::FileEntry> files = ListFilesRecursive(modelDir, 4);
    result = DetectEnhancementModelFromFiles(files, modelDir, requestedModelType, quantization);
    if (has_asset) {
        FillEnhancementDerivedCatalogMetadata(result, *asset_name_opt);
    } else {
        FillEnhancementDerivedCatalogMetadataUsingModelDirBasename(result, modelDir);
    }
    return result;
}

// Test-only: used by host-side model_detect_test; not used in production.
EnhancementDetectResult DetectEnhancementModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization
) {
    EnhancementDetectResult result;
    if (modelDir.empty()) {
        result.error = "Enhancement: model directory is empty";
        return result;
    }
    return DetectEnhancementModelFromFiles(files, modelDir, modelType, quantization);
}

} // namespace sherpaonnx
