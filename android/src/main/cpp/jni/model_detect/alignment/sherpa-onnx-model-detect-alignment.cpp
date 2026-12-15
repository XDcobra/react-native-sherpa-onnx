#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-validate-alignment.h"
#include "sherpa-onnx-catalog-metadata.h"
#include "model_language_catalog.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace sherpaonnx::model_detect;

static void AppendUniqueDetectionSource(std::vector<sherpaonnx::DetectionSource>& out, sherpaonnx::DetectionSource s) {
    if (std::find(out.begin(), out.end(), s) == out.end()) {
        out.push_back(s);
    }
}

sherpaonnx::AlignmentDetectResult DetectAlignmentModelFromFiles(
    const std::vector<FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization = ""
) {
    sherpaonnx::AlignmentDetectResult result;

    if (files.empty()) {
        AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kNameOnly);
        result.error = "Alignment: no files to scan in " + modelDir;
        return result;
    }

    AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kFileListing);

    const std::string wav2vec2Model =
        FindOnnxByAnyToken(files, {"wav2vec2", "model"}, quantization);

    // A bare model.onnx is claimed only with a wav2vec2 signal: a wav2vec2 file or folder name, or
    // the vocab.json that comes with the model; any other single ONNX file is not an aligner.
    const bool hasSignal = !FindOnnxByAnyToken(files, {"wav2vec2"}, quantization).empty() ||
                           ToLower(DirLeafName(modelDir)).find("wav2vec2") != std::string::npos ||
                           !FindFileByName(files, "vocab.json").empty();
    if (!wav2vec2Model.empty() && hasSignal) {
        result.detectedModels.push_back({sherpaonnx::AlignmentModelKindToString(sherpaonnx::AlignmentModelKind::kWav2Vec2), modelDir});
    }

    sherpaonnx::AlignmentModelKind selected = sherpaonnx::AlignmentModelKind::kUnknown;
    if (sherpaonnx::model_kinds::IsAutoModelType(modelType)) {
        if (!wav2vec2Model.empty() && hasSignal) {
            selected = sherpaonnx::AlignmentModelKind::kWav2Vec2;
        }
    } else {
        selected = sherpaonnx::ParseAlignmentModelType(modelType);
        if (selected == sherpaonnx::AlignmentModelKind::kUnknown) {
            result.error = "Alignment: unknown model type: " + modelType;
            return result;
        }
        AppendUniqueDetectionSource(result.detectionSources, sherpaonnx::DetectionSource::kExplicitModelType);
    }

    switch (selected) {
        case sherpaonnx::AlignmentModelKind::kWav2Vec2:
            result.paths.model = wav2vec2Model;
            result.paths.vocab = FindFileByName(files, "vocab.json");
            break;
        default:
            result.error = "Alignment: no compatible model type detected in " +
                           modelDir;
            return result;
    }

    auto validation =
        sherpaonnx::ValidateAlignmentPaths(selected, result.paths, modelDir);
    if (!validation.ok) {
        result.error = validation.error;
        return result;
    }

    result.selectedKind = selected;
    result.ok = true;
    return result;
}

} // namespace

namespace sherpaonnx {

using namespace model_detect;

AlignmentDetectResult DetectAlignmentModel(
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization
) {
    AlignmentDetectResult result;

    if (modelDir.empty()) {
        result.error = "Alignment: model directory is empty";
        return result;
    }
    if (!FileExists(modelDir) || !IsDirectory(modelDir)) {
        result.error =
            "Alignment: model directory does not exist or is not a directory: " +
            modelDir;
        return result;
    }

    const std::vector<model_detect::FileEntry> files = ListFilesRecursive(modelDir, 4);
    result = DetectAlignmentModelFromFiles(files, modelDir, modelType, quantization);

    // Fill catalog heuristics from directory basename (languages + quantization; alignment has no sizeTier)
    std::string ignoredSizeTier;
    FillDerivedCatalogMetadataFromBasename(result.derivedLanguages, result.quantization, ignoredSizeTier, modelDir);
    if ((result.quantization.empty() || result.quantization == "unknown") && !result.paths.model.empty()) {
        std::string fileQuant = DeriveQuantization(BaseName(result.paths.model));
        if (fileQuant != "unknown") {
            result.quantization = fileQuant;
        }
    }

    const std::string basename = DirLeafName(modelDir);
    AppendCuratedAlignmentLanguageRowsIfEmpty(result, basename);

    return result;
}

AlignmentDetectResult DetectAlignmentModelFromName(
    const std::string& assetName,
    const std::string& modelType,
    const std::string& quantization
) {
    AlignmentDetectResult result;
    AppendUniqueDetectionSource(result.detectionSources, DetectionSource::kNameOnly);
    if (assetName.empty()) {
        result.error = "Alignment: asset name is empty";
        return result;
    }
    const std::string type = sherpaonnx::model_kinds::IsAutoModelType(modelType)
        ? InferAlignmentModelTypeFromKey(assetName)
        : modelType;
    result.selectedKind = sherpaonnx::ParseAlignmentModelType(type);
    if (result.selectedKind == AlignmentModelKind::kUnknown) {
        result.error = "Alignment: no model type in name " + assetName;
        return result;
    }
    if (!quantization.empty()) result.quantization = quantization;
    std::string ignoredSizeTier;
    FillDerivedCatalogMetadata(result.derivedLanguages, result.quantization, ignoredSizeTier, assetName);
    AppendCuratedAlignmentLanguageRowsIfEmpty(result, assetName);
    return result;
}

// Test-only: used by host-side model_detect_test; not used in production.
AlignmentDetectResult DetectAlignmentModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization
) {
    AlignmentDetectResult result;
    if (modelDir.empty()) {
        result.error = "Alignment: model directory is empty";
        return result;
    }
    result = DetectAlignmentModelFromFiles(files, modelDir, modelType, quantization);
    std::string ignoredSizeTier;
    FillDerivedCatalogMetadataFromBasename(result.derivedLanguages, result.quantization, ignoredSizeTier, modelDir);
    if ((result.quantization.empty() || result.quantization == "unknown") && !result.paths.model.empty()) {
        std::string fileQuant = DeriveQuantization(BaseName(result.paths.model));
        if (fileQuant != "unknown") {
            result.quantization = fileQuant;
        }
    }
    const std::string basename = DirLeafName(modelDir);
    AppendCuratedAlignmentLanguageRowsIfEmpty(result, basename);
    return result;
}

} // namespace sherpaonnx
