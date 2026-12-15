/**
 * model_detect_test_utils.cpp
 *
 * Test-only implementations: fixture parsing and SttModelKind mapping.
 * Do not use in production code.
 */

#include "model_detect_test_utils.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace model_detect_test {

using namespace sherpaonnx;

static std::string Trim(const std::string& s) {
    size_t start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    size_t end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end == std::string::npos ? std::string::npos : end - start + 1);
}

static std::string ToLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

static std::string BaseName(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) return path;
    return path.substr(pos + 1);
}

std::vector<AssetBlock> ParseAsrStructureFile(const std::string& filePath, std::string* outError) {
    std::vector<AssetBlock> blocks;
    std::ifstream in(filePath);
    if (!in.is_open()) {
        if (outError) *outError = "Cannot open structure file: " + filePath;
        return blocks;
    }
    std::string line;
    AssetBlock* current = nullptr;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty()) continue;
        const std::string assetPrefix = "# Asset:";
        const std::string updatedAtPrefix = "# updated_at:";
        if (line.size() >= updatedAtPrefix.size() &&
            line.compare(0, updatedAtPrefix.size(), updatedAtPrefix) == 0) {
            continue;
        }
        if (line.size() >= assetPrefix.size() &&
            line.compare(0, assetPrefix.size(), assetPrefix) == 0) {
            std::string assetName = Trim(line.substr(assetPrefix.size()));
            blocks.push_back({});
            current = &blocks.back();
            current->assetName = assetName;
            current->modelDir.clear();
            current->pathLines.clear();
            continue;
        }
        if (!current) continue;
        current->pathLines.push_back(line);
        if (current->modelDir.empty() && !line.empty()) {
            std::string dir = line;
            if (dir.size() > 0 && (dir.back() == '/' || dir.back() == '\\'))
                dir.pop_back();
            current->modelDir = dir;
        }
    }
    return blocks;
}

std::map<std::string, std::string> ParseAsrExpectedCsv(const std::string& filePath, std::string* outError) {
    std::map<std::string, std::string> map;
    std::ifstream in(filePath);
    if (!in.is_open()) {
        if (outError) *outError = "Cannot open CSV file: " + filePath;
        return map;
    }
    std::string line;
    if (!std::getline(in, line) || Trim(line) != "asset_name,model_type") {
        if (outError) *outError = "Expected header asset_name,model_type in " + filePath;
        return map;
    }
    int lineNo = 1;  // header line
    while (std::getline(in, line)) {
        ++lineNo;
        line = Trim(line);
        if (line.empty()) continue;
        size_t comma = line.find(',');
        if (comma == std::string::npos) continue;
        std::string assetName = Trim(line.substr(0, comma));
        std::string modelType = Trim(line.substr(comma + 1));
        if (assetName.empty()) continue;
        if (modelType.empty()) {
            if (outError) {
                *outError = "Empty model_type for asset '" + assetName + "' at line " +
                            std::to_string(lineNo) + " in " + filePath;
            }
            map.clear();
            return map;
        }
        map[assetName] = modelType;
    }
    return map;
}

std::vector<sherpaonnx::model_detect::FileEntry> BuildFileEntriesFromPathLines(
    const std::string& modelDir,
    const std::vector<std::string>& pathLines) {
    std::vector<sherpaonnx::model_detect::FileEntry> entries;
    for (const auto& path : pathLines) {
        if (path.empty()) continue;
        if (path.size() >= 1 && (path.back() == '/' || path.back() == '\\'))
            continue;
        sherpaonnx::model_detect::FileEntry e;
        e.path = path;
        std::string name = BaseName(path);
        e.name = name;
        e.nameLower = ToLower(name);
        e.size = 1;
        entries.push_back(e);
    }
    return entries;
}

// Thin wrappers over the production kind tables (sherpa-onnx-model-kinds.inc.h): the tests assert
// against the same strings the bridges receive. Only the fixture CSV spelling "zipformer" for an
// STT transducer is test-side.
SttModelKind SttKindFromString(const std::string& modelType) {
    if (ToLower(Trim(modelType)) == "zipformer") return SttModelKind::kTransducer;
    return ParseSttModelType(modelType);
}
std::string SttKindToString(SttModelKind kind) { return SttModelKindToString(kind); }

TtsModelKind TtsKindFromString(const std::string& modelType) { return ParseTtsModelType(modelType); }
std::string TtsKindToString(TtsModelKind kind) { return TtsModelKindToString(kind); }

EnhancementModelKind EnhancementKindFromString(const std::string& modelType) {
    return ParseEnhancementModelType(modelType);
}
std::string EnhancementKindToString(EnhancementModelKind kind) {
    return EnhancementModelKindToString(kind);
}

SeparationModelKind SeparationKindFromString(const std::string& modelType) {
    return ParseSeparationModelType(modelType);
}
std::string SeparationKindToString(SeparationModelKind kind) { return SeparationModelKindToString(kind); }

SpeakerEmbeddingModelKind SpeakerEmbeddingKindFromString(const std::string& modelType) {
    return ParseSpeakerEmbeddingModelType(modelType);
}
std::string SpeakerEmbeddingKindToString(SpeakerEmbeddingModelKind kind) {
    return SpeakerEmbeddingModelKindToString(kind);
}

DiarizationModelKind DiarizationKindFromString(const std::string& modelType) {
    return ParseDiarizationModelType(modelType);
}
std::string DiarizationKindToString(DiarizationModelKind kind) {
    return DiarizationModelKindToString(kind);
}

VadModelKind VadKindFromString(const std::string& modelType) { return ParseVadModelType(modelType); }
std::string VadKindToString(VadModelKind kind) { return VadModelKindToString(kind); }

PunctuationModelKind PunctuationKindFromString(const std::string& modelType) {
    return ParsePunctuationModelType(modelType);
}
std::string PunctuationKindToString(PunctuationModelKind kind) {
    return PunctuationModelKindToString(kind);
}

OcrModelKind OcrKindFromString(const std::string& modelType) { return ParseOcrModelType(modelType); }
std::string OcrKindToString(OcrModelKind kind) { return OcrModelKindToString(kind); }

AudioTaggingModelKind AudioTaggingKindFromString(const std::string& modelType) {
    return ParseAudioTaggingModelType(modelType);
}
std::string AudioTaggingKindToString(AudioTaggingModelKind kind) {
    return AudioTaggingModelKindToString(kind);
}

}  // namespace model_detect_test
