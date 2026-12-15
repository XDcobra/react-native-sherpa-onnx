#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "onnx-model-metadata.h"
#include "sherpa-onnx-speaker-embedding-online-guard.h"
#include "sherpa-onnx-validate-speaker-embedding.h"
#include "sherpa-onnx-catalog-metadata.h"
#include "model_language_catalog.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace sherpaonnx::model_detect;
using sherpaonnx::speaker_embedding::online_guard::LooksLikeAbsolutePath;
using sherpaonnx::speaker_embedding::online_guard::RunOnlineCompatibilityGuard;

void AppendUniqueDetectionSource(
    std::vector<sherpaonnx::DetectionSource>& out,
    sherpaonnx::DetectionSource s
) {
    if (std::find(out.begin(), out.end(), s) == out.end()) {
        out.push_back(s);
    }
}

std::vector<sherpaonnx::SpeakerEmbeddingModelKind> GetKindsFromDirNameSpeakerEmbedding(
    const std::string& modelDir
) {
    std::vector<sherpaonnx::SpeakerEmbeddingModelKind> out;
    std::string lower = ToLower(sherpaonnx::model_detect::DirLeafName(modelDir));

    auto add = [&out](sherpaonnx::SpeakerEmbeddingModelKind k) {
        if (std::find(out.begin(), out.end(), k) == out.end()) {
            out.push_back(k);
        }
    };

    if (lower.find("wespeaker") != std::string::npos) {
        add(sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker);
    }
    if (lower.find("3dspeaker") != std::string::npos ||
        lower.find("3d-speaker") != std::string::npos) {
        add(sherpaonnx::SpeakerEmbeddingModelKind::k3dSpeaker);
    }
    if (lower.find("nemo") != std::string::npos ||
        lower.find("titanet") != std::string::npos ||
        lower.find("speakernet") != std::string::npos) {
        add(sherpaonnx::SpeakerEmbeddingModelKind::kNemo);
    }
    return out;
}

sherpaonnx::SpeakerEmbeddingDetectResult DetectSpeakerEmbeddingModelFromFiles(
    const std::vector<FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization
) {
    sherpaonnx::SpeakerEmbeddingDetectResult result;

    const std::string requestedModelType = sherpaonnx::model_kinds::AutoOrModelType(modelType);

    if (files.empty()) {
        AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kNameOnly);
        std::vector<sherpaonnx::SpeakerEmbeddingModelKind> nameKinds =
            GetKindsFromDirNameSpeakerEmbedding(modelDir);
        for (sherpaonnx::SpeakerEmbeddingModelKind k : nameKinds) {
            result.detectedModels.push_back({sherpaonnx::SpeakerEmbeddingModelKindToString(k), modelDir});
        }
        static constexpr const char* kNameOnlyErr =
            "SpeakerEmbedding: heuristic name-only detection cannot validate model files; "
            "run filesystem-backed detection for full validation and metadata guard checks.";
        if (requestedModelType != "auto") {
            sherpaonnx::SpeakerEmbeddingModelKind selected =
                sherpaonnx::ParseSpeakerEmbeddingModelType(requestedModelType);
            if (selected == sherpaonnx::SpeakerEmbeddingModelKind::kUnknown) {
                result.error = "SpeakerEmbedding: unknown model type: " + requestedModelType;
                return result;
            }
            AppendUniqueDetectionSource(
                result.detectionSources, sherpaonnx::DetectionSource::kExplicitModelType);
            result.selectedKind = selected;
            result.isStreaming = false;
            result.detectedModels.clear();
            result.detectedModels.push_back({sherpaonnx::SpeakerEmbeddingModelKindToString(selected), modelDir});
            result.ok = false;
            result.error = kNameOnlyErr;
            return result;
        }
        if (nameKinds.empty()) {
            result.error =
                "SpeakerEmbedding: no model type inferred from directory name (name-only mode).";
            return result;
        }
        result.selectedKind = nameKinds[0];
        result.isStreaming = false;
        AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kDirName);
        result.ok = false;
        result.error = kNameOnlyErr;
        return result;
    }

    AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kFileListing);

    std::string wespeakerModel =
        FindOnnxByAnyToken(files, {"wespeaker"}, quantization);
    std::string threeDSpeakerModel =
        FindOnnxByAnyToken(files, {"3dspeaker", "3d-speaker"}, quantization);
    std::string nemoModel =
        FindOnnxByAnyToken(files, {"nemo", "titanet", "speakernet"}, quantization);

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

    if (!wespeakerModel.empty()) {
        result.detectedModels.push_back({sherpaonnx::SpeakerEmbeddingModelKindToString(sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker), modelDir});
    }
    if (!threeDSpeakerModel.empty()) {
        result.detectedModels.push_back({sherpaonnx::SpeakerEmbeddingModelKindToString(sherpaonnx::SpeakerEmbeddingModelKind::k3dSpeaker), modelDir});
    }
    if (!nemoModel.empty()) {
        result.detectedModels.push_back({sherpaonnx::SpeakerEmbeddingModelKindToString(sherpaonnx::SpeakerEmbeddingModelKind::kNemo), modelDir});
    }

    sherpaonnx::SpeakerEmbeddingModelKind selected =
        sherpaonnx::SpeakerEmbeddingModelKind::kUnknown;
    if (requestedModelType == "auto") {
        std::vector<sherpaonnx::SpeakerEmbeddingModelKind> nameKinds =
            GetKindsFromDirNameSpeakerEmbedding(modelDir);
        bool selectedFromDir = false;
        if (!nameKinds.empty()) {
            for (const auto kind : nameKinds) {
                if (kind == sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker &&
                    (!wespeakerModel.empty() || !genericModel.empty())) {
                    selected = kind;
                    if (wespeakerModel.empty()) wespeakerModel = genericModel;
                    selectedFromDir = true;
                    break;
                }
                if (kind == sherpaonnx::SpeakerEmbeddingModelKind::k3dSpeaker &&
                    (!threeDSpeakerModel.empty() || !genericModel.empty())) {
                    selected = kind;
                    if (threeDSpeakerModel.empty()) threeDSpeakerModel = genericModel;
                    selectedFromDir = true;
                    break;
                }
                if (kind == sherpaonnx::SpeakerEmbeddingModelKind::kNemo && (!nemoModel.empty() || !genericModel.empty())) {
                    selected = kind;
                    if (nemoModel.empty()) nemoModel = genericModel;
                    selectedFromDir = true;
                    break;
                }
            }
        }
        if (selectedFromDir) {
            AppendUniqueDetectionSource(
                result.detectionSources, sherpaonnx::DetectionSource::kDirName);
        } else if (!wespeakerModel.empty()) {
            selected = sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker;
            AppendUniqueDetectionSource(
                result.detectionSources, sherpaonnx::DetectionSource::kFallbackOrder);
        } else if (!threeDSpeakerModel.empty()) {
            selected = sherpaonnx::SpeakerEmbeddingModelKind::k3dSpeaker;
            AppendUniqueDetectionSource(
                result.detectionSources, sherpaonnx::DetectionSource::kFallbackOrder);
        } else if (!nemoModel.empty()) {
            selected = sherpaonnx::SpeakerEmbeddingModelKind::kNemo;
            AppendUniqueDetectionSource(
                result.detectionSources, sherpaonnx::DetectionSource::kFallbackOrder);
        } else if (!genericModel.empty()) {
            // A bare model.onnx / single .onnx is claimed only when its metadata `framework`
            // names the speaker-embedding kind; any other single ONNX file is not.
            sherpaonnx::model_detect::OnnxMetadataCache metadata;
            const auto& props = metadata.Props(genericModel);
            const auto it = props.find("framework");
            const auto metaKind = it == props.end()
                ? sherpaonnx::SpeakerEmbeddingModelKind::kUnknown
                : sherpaonnx::ParseSpeakerEmbeddingModelType(it->second);
            if (metaKind == sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker) {
                wespeakerModel = genericModel;
            } else if (metaKind == sherpaonnx::SpeakerEmbeddingModelKind::k3dSpeaker) {
                threeDSpeakerModel = genericModel;
            } else if (metaKind == sherpaonnx::SpeakerEmbeddingModelKind::kNemo) {
                nemoModel = genericModel;
            }
            if (metaKind != sherpaonnx::SpeakerEmbeddingModelKind::kUnknown) {
                selected = metaKind;
                AppendUniqueDetectionSource(
                    result.detectionSources, sherpaonnx::DetectionSource::kFallbackOrder);
            }
        }
    } else {
        selected = sherpaonnx::ParseSpeakerEmbeddingModelType(requestedModelType);
        if (selected == sherpaonnx::SpeakerEmbeddingModelKind::kUnknown) {
            result.error = "SpeakerEmbedding: unknown model type: " + requestedModelType;
            return result;
        }
        if (selected == sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker && wespeakerModel.empty()) {
            wespeakerModel = genericModel;
        } else if (selected == sherpaonnx::SpeakerEmbeddingModelKind::k3dSpeaker && threeDSpeakerModel.empty()) {
            threeDSpeakerModel = genericModel;
        } else if (selected == sherpaonnx::SpeakerEmbeddingModelKind::kNemo && nemoModel.empty()) {
            nemoModel = genericModel;
        }
        AppendUniqueDetectionSource(
            result.detectionSources, sherpaonnx::DetectionSource::kExplicitModelType);
    }

    result.selectedKind = selected;
    result.isStreaming = false;

    switch (selected) {
        case sherpaonnx::SpeakerEmbeddingModelKind::kWespeaker:
            result.paths.model = wespeakerModel;
            break;
        case sherpaonnx::SpeakerEmbeddingModelKind::k3dSpeaker:
            result.paths.model = threeDSpeakerModel;
            break;
        case sherpaonnx::SpeakerEmbeddingModelKind::kNemo:
            result.paths.model = nemoModel;
            break;
        default:
            result.error =
                "SpeakerEmbedding: no compatible model type detected in " + modelDir;
            return result;
    }

    auto validation =
        sherpaonnx::ValidateSpeakerEmbeddingPaths(selected, result.paths, modelDir);
    if (!validation.ok) {
        result.error = validation.error;
        return result;
    }

    if (FileExists(result.paths.model)) {
        const auto guard = RunOnlineCompatibilityGuard(selected, result.paths.model);
        if (!guard.passed) {
            result.error = "SpeakerEmbedding: metadata compatibility guard failed for " +
                           std::string(sherpaonnx::SpeakerEmbeddingModelKindToString(selected)) + " model '" +
                           result.paths.model + "': " +
                           (guard.error.empty() ? "unknown reason" : guard.error);
            return result;
        }
    } else if (LooksLikeAbsolutePath(result.paths.model)) {
        result.error =
            "SpeakerEmbedding: resolved model file does not exist: " + result.paths.model;
        return result;
    }

    std::string ignoredSizeTier;
    FillDerivedCatalogMetadataFromBasename(
        result.derivedLanguages, result.quantization, ignoredSizeTier, modelDir);
    if ((result.quantization.empty() || result.quantization == "unknown") && !result.paths.model.empty()) {
        std::string fileQuant = sherpaonnx::DeriveQuantization(sherpaonnx::model_detect::BaseName(result.paths.model));
        if (fileQuant != "unknown") {
            result.quantization = fileQuant;
        }
    }

    result.ok = true;
    return result;
}

} // namespace

namespace sherpaonnx {

using namespace model_detect;

SpeakerEmbeddingDetectResult DetectSpeakerEmbeddingModel(
    const std::optional<std::string>& model_dir_opt,
    const std::optional<std::string>& asset_name_opt,
    const std::string& modelType,
    const std::string& quantization
) {
    SpeakerEmbeddingDetectResult result;

    const bool has_dir = model_dir_opt && !model_dir_opt->empty();
    const bool has_asset = asset_name_opt && !asset_name_opt->empty();
    const std::string requestedModelType = sherpaonnx::model_kinds::AutoOrModelType(modelType);

    if (!has_dir && !has_asset) {
        result.error = "SpeakerEmbedding: modelDir and assetName are both empty";
        return result;
    }

    if (!has_dir && has_asset) {
        const std::string& assetName = *asset_name_opt;
        const std::string syntheticDir = std::string("m/") + assetName;
        result = DetectSpeakerEmbeddingModelFromFiles({}, syntheticDir, requestedModelType, quantization);
        std::string ignoredSizeTier;
        FillDerivedCatalogMetadata(result.derivedLanguages, result.quantization, ignoredSizeTier, assetName);
        ApplyCuratedSpeakerEmbeddingLanguageRows(result, assetName);
        return result;
    }

    const std::string& modelDir = *model_dir_opt;

    if (modelDir.empty()) {
        result.error = "SpeakerEmbedding: model directory is empty";
        return result;
    }
    if (!FileExists(modelDir) || !IsDirectory(modelDir)) {
        result.error =
            "SpeakerEmbedding: model directory does not exist or is not a directory: " +
            modelDir;
        return result;
    }

    const std::vector<model_detect::FileEntry> files = ListFilesRecursive(modelDir, 4);
    result = DetectSpeakerEmbeddingModelFromFiles(files, modelDir, requestedModelType, quantization);
    if (has_asset && (result.quantization.empty() || result.quantization == "unknown")) {
        std::string ignoredSizeTier;
        FillDerivedCatalogMetadata(result.derivedLanguages, result.quantization, ignoredSizeTier, *asset_name_opt);
    }
    if (has_asset) {
        ApplyCuratedSpeakerEmbeddingLanguageRows(result, *asset_name_opt);
    } else {
        ApplyCuratedSpeakerEmbeddingLanguageRows(
            result, model_detect::DirLeafName(modelDir));
    }
    return result;
}

SpeakerEmbeddingDetectResult DetectSpeakerEmbeddingModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization
) {
    SpeakerEmbeddingDetectResult result;
    if (modelDir.empty()) {
        result.error = "SpeakerEmbedding: model directory is empty";
        return result;
    }
    return DetectSpeakerEmbeddingModelFromFiles(files, modelDir, modelType, quantization);
}

} // namespace sherpaonnx
