/**
 * sherpa-onnx-model-detect-tts.cpp
 *
 * Purpose: Detects TTS model type and fills TtsModelPaths from a model directory. Used by
 * nativeDetectTtsModel (module-jni). Supports Vits, Matcha, Kokoro, Kitten, Pocket, Zipvoice, Supertonic.
 *
 * --- Detection pipeline (overview) ---
 *
 * 1. Gather files in modelDir (recursive), then map file names to logical paths (ttsModel,
 *    acousticModel, vocoder, encoder, decoder, lmFlow, lmMain, textConditioner, tokens, lexicon,
 *    voices, vocabJson, tokenScoresJson). Path hints from directory name (isLikelyVits,
 *    isLikelyKitten, isLikelyKokoro).
 *
 * 2. Capabilities (hasVits, hasMatcha, hasPocket, hasZipvoice, hasVoicesFile): which
 *    model types are *possible* given the paths. Multiple can be true (e.g. voices.bin can satisfy
 *    both Kokoro and Kitten).
 *
 * 3. detectedModels (for UI "Select model type"): built from capabilities only. Every kind with
 *    the corresponding has* == true is added (with existing rules: zipvoice only if !hasMatcha,
 *    vits when hasVits and no voices or ambiguous folder name).
 *
 * 4. selectedKind: from ResolveTtsKind(). If modelType is explicit, use it if capabilities allow.
 *    If modelType == "auto": Priority 1 = folder name (GetKindsFromDirNameTts: tokens like "vits",
 *    "matcha", "kokoro" in dir name --> candidate kinds). Priority 2 = among those candidates, pick
 *    the first that CapabilitySupportsTtsKind(). Fallback = file-only order (matcha --> pocket -->
 *    zipvoice --> kokoro/kitten --> vits).
 *
 * 5. paths: all gathered paths are written into result.paths; the selected kind determines which
 *    engine is used at runtime.
 *
 * Result to caller: ok, error, detectedModels (list), selectedKind (single), paths.
 */
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-catalog-metadata.h"
#include "sherpa-onnx-tts-catalog-metadata.h"
#include "model_language_catalog.h"
#include "sherpa-onnx-validate-tts.h"
#include "onnx-model-metadata.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef __ANDROID__
#include <android/log.h>
#define LOG_TAG "TtsModelDetect"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#elif defined(__APPLE__)
#define LOGI(...) \
    do { \
        fprintf(stderr, "[TtsModelDetect] "); \
        fprintf(stderr, __VA_ARGS__); \
        fprintf(stderr, "\n"); \
    } while (0)
#define LOGE(...) \
    do { \
        fprintf(stderr, "[TtsModelDetect] ERROR "); \
        fprintf(stderr, __VA_ARGS__); \
        fprintf(stderr, "\n"); \
    } while (0)
#else
#define LOGI(...) ((void)0)
#define LOGE(...) ((void)0)
#endif

namespace sherpaonnx {
namespace {

using model_detect::ToLower;

TtsModelKind ParseTtsModelType(const std::string& modelType) {
    if (modelType == "vits") return TtsModelKind::kVits;
    if (modelType == "matcha") return TtsModelKind::kMatcha;
    if (modelType == "kokoro") return TtsModelKind::kKokoro;
    if (modelType == "kitten") return TtsModelKind::kKitten;
    if (modelType == "pocket") return TtsModelKind::kPocket;
    if (modelType == "zipvoice") return TtsModelKind::kZipvoice;
    if (modelType == "supertonic") return TtsModelKind::kSupertonic;
    return TtsModelKind::kUnknown;
}

/** Returns true if the given kind is supported by the current paths and hints (required files present).
 *  espeak-ng-data / dataDir is ignored (sherpa-onnx 2.0.1). Lexicon is optional at detect time. */
static bool CapabilitySupportsTtsKind(
    TtsModelKind kind,
    bool hasVits,
    bool hasMatcha,
    bool hasPocket,
    bool hasZipvoice,
    bool hasSupertonic,
    bool hasVoicesFile
) {
    switch (kind) {
        case TtsModelKind::kVits:
            return hasVits;
        case TtsModelKind::kMatcha:
            return hasMatcha;
        case TtsModelKind::kKokoro:
        case TtsModelKind::kKitten:
            return hasVoicesFile;
        case TtsModelKind::kPocket:
            return hasPocket;
        case TtsModelKind::kZipvoice:
            return hasZipvoice;
        case TtsModelKind::kSupertonic:
            return hasSupertonic;
        default:
            return false;
    }
}

/**
 * Priority 1: Collect candidate TTS kinds from the model directory name (last path component).
 * Tokens like "vits", "matcha", "kokoro" are matched case-insensitively. Returns candidates in a
 * fixed priority order for file-based disambiguation when multiple names match.
 */
static std::vector<TtsModelKind> GetKindsFromDirNameTts(const std::string& modelDir) {
    using namespace model_detect;
    std::string lower = ToLower(DirLeafName(modelDir));

    std::vector<TtsModelKind> out;
    auto add = [&out](TtsModelKind k) {
        if (std::find(out.begin(), out.end(), k) == out.end())
            out.push_back(k);
    };

    if (lower.find("matcha") != std::string::npos) add(TtsModelKind::kMatcha);
    if (lower.find("pocket") != std::string::npos) add(TtsModelKind::kPocket);
    if (lower.find("zipvoice") != std::string::npos) add(TtsModelKind::kZipvoice);
    if (lower.find("supertonic") != std::string::npos) add(TtsModelKind::kSupertonic);
    if (lower.find("kokoro") != std::string::npos) add(TtsModelKind::kKokoro);
    if (lower.find("kitten") != std::string::npos) add(TtsModelKind::kKitten);
    if (lower.find("vits") != std::string::npos) add(TtsModelKind::kVits);

    return out;
}

static void AppendUniqueDetectionSource(std::vector<DetectionSource>& out, DetectionSource s) {
    if (std::find(out.begin(), out.end(), s) == out.end()) {
        out.push_back(s);
    }
}

static const char* TtsModelKindTag(TtsModelKind k) {
    switch (k) {
        case TtsModelKind::kVits: return "vits";
        case TtsModelKind::kMatcha: return "matcha";
        case TtsModelKind::kKokoro: return "kokoro";
        case TtsModelKind::kKitten: return "kitten";
        case TtsModelKind::kPocket: return "pocket";
        case TtsModelKind::kZipvoice: return "zipvoice";
        case TtsModelKind::kSupertonic: return "supertonic";
        default: return "unknown";
    }
}

/** True when the ONNX `model_type` metadata names a VITS family model ("vits", "melo-vits"). */
static bool MetadataSaysVits(const std::unordered_map<std::string, std::string>& props) {
    auto it = props.find("model_type");
    if (it == props.end()) return false;
    std::string v = ToLower(it->second);
    const size_t b = v.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return false;
    v = v.substr(b, v.find_last_not_of(" \t\r\n") - b + 1);
    return v == "vits" || v == "melo-vits";
}

/** Shared detection logic: runs on a pre-built file list. No filesystem listing; logging when called from DetectTtsModel.
 *  `metadata` caches the ONNX metadata of the files read during this call. */
static TtsDetectResult DetectTtsModelFromFiles(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization,
    model_detect::OnnxMetadataCache& metadata
) {
    using namespace model_detect;

    TtsDetectResult result;

    if (files.empty()) {
        AppendUniqueDetectionSource(result.detectionSources, DetectionSource::kNameOnly);
        std::vector<TtsModelKind> nameKinds = GetKindsFromDirNameTts(modelDir);
        for (TtsModelKind k : nameKinds) {
            result.detectedModels.push_back({TtsModelKindTag(k), modelDir});
        }
        static constexpr const char* kNameOnlyErr =
            "TTS: Name-only detection cannot validate files; run a full directory scan before createTts.";
        if (modelType != "auto") {
            TtsModelKind sel = ParseTtsModelType(modelType);
            if (sel == TtsModelKind::kUnknown) {
                result.error = "TTS: Unknown model type: " + modelType;
                return result;
            }
            AppendUniqueDetectionSource(result.detectionSources, DetectionSource::kExplicitModelType);
            result.selectedKind = sel;
            result.detectedModels.clear();
            result.detectedModels.push_back({TtsModelKindTag(sel), modelDir});
            result.ok = false;
            result.error = kNameOnlyErr;
            return result;
        }
        if (nameKinds.empty()) {
            result.error = "TTS: No model type inferred from directory name (name-only mode).";
            return result;
        }
        result.selectedKind = nameKinds[0];
        AppendUniqueDetectionSource(result.detectionSources, DetectionSource::kDirName);
        result.ok = false;
        result.error = kNameOnlyErr;
        return result;
    }

    AppendUniqueDetectionSource(result.detectionSources, DetectionSource::kFileListing);

    std::string tokensFile = FindFileByName(files, "tokens.txt");
    std::vector<LexiconCandidate> lexiconCandidates = FindLexiconCandidates(files, modelDir);
    std::string voicesFile = FindFileByName(files, "voices.bin");

    std::string acousticModel = FindOnnxByAnyToken(files, {"acoustic_model", "acoustic-model"}, quantization);
    std::string vocoder = FindOnnxByAnyToken(files, {"vocoder", "vocos"}, quantization);
    std::string encoder = FindOnnxByAnyToken(files, {"encoder"}, quantization);
    std::string decoder = FindOnnxByAnyToken(files, {"decoder"}, quantization);
    std::string lmFlow = FindOnnxByAnyToken(files, {"lm_flow", "lm-flow"}, quantization);
    std::string lmMain = FindOnnxByAnyToken(files, {"lm_main", "lm-main"}, quantization);
    std::string textConditioner = FindOnnxByAnyToken(files, {"text_conditioner", "text-conditioner"}, quantization);
    std::string vocabJsonFile = FindFileByName(files, "vocab.json");
    std::string tokenScoresJsonFile = FindFileByName(files, "token_scores.json");
    std::string durationPredictor = FindOnnxByAnyToken(files, {"duration_predictor", "duration-predictor"}, quantization);
    std::string textEncoderSupertonic = FindOnnxByAnyToken(files, {"text_encoder", "text-encoder"}, quantization);
    std::string vectorEstimator = FindOnnxByAnyToken(files, {"vector_estimator", "vector-estimator"}, quantization);
    std::string ttsJsonFile = FindFileByName(files, "tts.json");
    std::string unicodeIndexerFile = FindFileByName(files, "unicode_indexer.bin");
    std::string voiceStyleFile = FindFileByName(files, "voice.bin");

    std::vector<std::string> modelExcludes = {
        "acoustic", "vocoder", "encoder", "decoder", "joiner",
        // Supertonic component models are not VITS monolithic model.onnx files.
        "duration_predictor", "duration-predictor",
        "text_encoder", "text-encoder",
        "vector_estimator", "vector-estimator"
    };
    std::string ttsModel = FindOnnxByAnyToken(files, {"model"}, quantization);
    if (ttsModel.empty()) {
        ttsModel = ChooseBestModelFile(files, modelExcludes, quantization);
    }

    // Name hints come from the folder name only; a parent folder must not decide the model family.
    std::string modelDirLower = ToLower(DirLeafName(modelDir));
    // VITS needs a model.onnx-like file and tokens.txt, and a TTS signal: single-file ASR packs
    // (SenseVoice, NeMo CTC, Paraformer, ...) have the same two files. Signals: ONNX model_type
    // vits / melo-vits, a lexicon, an espeak-ng-data folder, or "vits" in the folder name.
    bool hasVits = !ttsModel.empty() && !tokensFile.empty();
    if (hasVits) {
        const bool hasTtsSignal =
            MetadataSaysVits(metadata.Props(ttsModel)) || !lexiconCandidates.empty() ||
            !FindDirectoryUnderRoot(files, modelDir, "espeak-ng-data").empty() ||
            modelDirLower.find("vits") != std::string::npos;
        // No signal (user export without metadata): an ASR-shaped vocabulary is not a VITS model;
        // anything else keeps the VITS claim.
        if (!hasTtsSignal && TokensLookLikeAsrVocabulary(tokensFile)) {
            hasVits = false;
        }
    }
    bool isLikelyMatcha = modelDirLower.find("matcha") != std::string::npos;
    bool hasMatcha = (!acousticModel.empty() && !vocoder.empty())
        || (isLikelyMatcha && !ttsModel.empty() && !tokensFile.empty());
    if (hasMatcha && acousticModel.empty())
        acousticModel = ttsModel;  // single-file Matcha: model.onnx is the acoustic model
    bool hasVoicesFile = !voicesFile.empty();
    bool isLikelyZipvoice = modelDirLower.find("zipvoice") != std::string::npos;
    bool hasZipvoice = !encoder.empty() && !decoder.empty() && !vocoder.empty();
    if (isLikelyZipvoice && !encoder.empty() && !decoder.empty() && vocoder.empty()) {
        result.ok = false;
        result.error = "TTS: Zipvoice distill variant (no vocoder) is not supported. Use a full Zipvoice model with vocoder or add vocos_24khz.onnx separately.";
        return result;
    }
    bool hasPocket = !lmFlow.empty() && !lmMain.empty() && !encoder.empty() && !decoder.empty() &&
                     !textConditioner.empty() && !vocabJsonFile.empty() && !tokenScoresJsonFile.empty();
    bool hasSupertonic = !durationPredictor.empty() && !textEncoderSupertonic.empty() &&
                         !vectorEstimator.empty() && !vocoder.empty() && !ttsJsonFile.empty() &&
                         !unicodeIndexerFile.empty() && !voiceStyleFile.empty();
    bool isLikelyKitten = modelDirLower.find("kitten") != std::string::npos;
    bool isLikelyKokoro = modelDirLower.find("kokoro") != std::string::npos;

    if (hasMatcha) result.detectedModels.push_back({"matcha", modelDir});
    if (hasPocket) result.detectedModels.push_back({"pocket", modelDir});
    if (hasZipvoice && !hasMatcha) result.detectedModels.push_back({"zipvoice", modelDir});
    if (hasSupertonic) result.detectedModels.push_back({"supertonic", modelDir});
    if (hasVoicesFile) {
        if (isLikelyKitten && !isLikelyKokoro) {
            result.detectedModels.push_back({"kitten", modelDir});
        } else if (isLikelyKokoro && !isLikelyKitten) {
            result.detectedModels.push_back({"kokoro", modelDir});
        } else {
            result.detectedModels.push_back({"kokoro", modelDir});
            result.detectedModels.push_back({"kitten", modelDir});
        }
    }
    if (hasVits) {
        bool isLikelyVits = modelDirLower.find("vits") != std::string::npos;
        bool voicesAmbiguous = !isLikelyKitten && !isLikelyKokoro;
        bool addVits = !hasVoicesFile || isLikelyVits || voicesAmbiguous;
        if (addVits) result.detectedModels.push_back({"vits", modelDir});
    }

    TtsModelKind selected = TtsModelKind::kUnknown;
    if (modelType != "auto") {
        selected = ParseTtsModelType(modelType);
        if (selected == TtsModelKind::kUnknown) {
            result.error = "TTS: Unknown model type: " + modelType;
            return result;
        }
        AppendUniqueDetectionSource(result.detectionSources, DetectionSource::kExplicitModelType);
    } else {
        std::vector<TtsModelKind> nameCandidates = GetKindsFromDirNameTts(modelDir);
        bool pickedFromDir = false;
        if (!nameCandidates.empty()) {
            for (TtsModelKind k : nameCandidates) {
                if (CapabilitySupportsTtsKind(k, hasVits, hasMatcha, hasPocket, hasZipvoice, hasSupertonic,
                                              hasVoicesFile)) {
                    selected = k;
                    pickedFromDir = true;
                    break;
                }
            }
        }
        if (pickedFromDir) {
            AppendUniqueDetectionSource(result.detectionSources, DetectionSource::kDirName);
        } else if (selected == TtsModelKind::kUnknown) {
            if (hasMatcha) selected = TtsModelKind::kMatcha;
            else if (hasPocket) selected = TtsModelKind::kPocket;
            else if (hasZipvoice) selected = TtsModelKind::kZipvoice;
            else if (hasSupertonic) selected = TtsModelKind::kSupertonic;
            else if (hasVoicesFile) {
                if (isLikelyKitten && !isLikelyKokoro) selected = TtsModelKind::kKitten;
                else if (isLikelyKokoro && !isLikelyKitten) selected = TtsModelKind::kKokoro;
                else selected = TtsModelKind::kKokoro;
            } else if (hasVits) selected = TtsModelKind::kVits;
            if (selected != TtsModelKind::kUnknown) {
                AppendUniqueDetectionSource(result.detectionSources, DetectionSource::kFallbackOrder);
            }
        }
    }

    if (selected == TtsModelKind::kUnknown) {
        result.error = "TTS: No compatible model type detected in " + modelDir;
        return result;
    }

    std::string lexiconPath = ResolveLexiconPath(lexiconCandidates, "");
    result.lexiconLanguages = std::move(lexiconCandidates);

    if (selected == TtsModelKind::kMatcha && !acousticModel.empty() && vocoder.empty()) {
        vocoder = acousticModel;
    }

    result.selectedKind = selected;
    result.paths.ttsModel = ttsModel;
    result.paths.tokens = tokensFile;
    result.paths.lexicon = lexiconPath;
    result.paths.voices = voicesFile;
    result.paths.acousticModel = acousticModel;
    result.paths.vocoder = vocoder;
    result.paths.encoder = encoder;
    result.paths.decoder = decoder;
    result.paths.lmFlow = lmFlow;
    result.paths.lmMain = lmMain;
    result.paths.textConditioner = textConditioner;
    result.paths.vocabJson = vocabJsonFile;
    result.paths.tokenScoresJson = tokenScoresJsonFile;
    result.paths.durationPredictor = durationPredictor;
    result.paths.textEncoder = textEncoderSupertonic;
    result.paths.vectorEstimator = vectorEstimator;
    result.paths.ttsJson = ttsJsonFile;
    result.paths.unicodeIndexer = unicodeIndexerFile;
    result.paths.voiceStyle = voiceStyleFile;

    auto validation = ValidateTtsPaths(selected, result.paths, modelDir);
    if (!validation.ok) {
        result.ok = false;
        result.error = validation.error;
        return result;
    }

    result.ok = true;
    return result;
}

/** Speaker count from model files (no engine load); -1 when unknown or not applicable. */
int32_t ReadTtsSpeakerCount(const TtsDetectResult& result, model_detect::OnnxMetadataCache& metadata) {
    switch (result.selectedKind) {
        case TtsModelKind::kVits:
        case TtsModelKind::kKokoro:
        case TtsModelKind::kKitten:
            return result.paths.ttsModel.empty()
                ? -1
                : metadata.Int(result.paths.ttsModel, "n_speakers", -1);
        case TtsModelKind::kMatcha:
            return result.paths.acousticModel.empty()
                ? -1
                : metadata.Int(result.paths.acousticModel, "n_speakers", -1);
        case TtsModelKind::kSupertonic:
            return result.paths.voiceStyle.empty()
                ? -1
                : model_detect::ReadSupertonicVoiceStyleSpeakerCount(result.paths.voiceStyle);
        default:
            // zipvoice / pocket: voices come from reference audio, no speaker ids.
            return -1;
    }
}

} // namespace

TtsDetectResult DetectTtsModel(
    const std::optional<std::string>& model_dir_opt,
    const std::optional<std::string>& asset_name_opt,
    const std::string& modelType,
    const std::string& quantization) {
    using namespace model_detect;

    TtsDetectResult result;

    const bool has_dir = model_dir_opt && !model_dir_opt->empty();
    const bool has_asset = asset_name_opt && !asset_name_opt->empty();

    if (!has_dir && !has_asset) {
        result.error = "TTS: modelDir and assetName are both empty";
        LOGE("%s", result.error.c_str());
        return result;
    }

    LOGI("DetectTtsModel: has_dir=%d has_asset=%d modelType=%s quantization=%s",
         static_cast<int>(has_dir), static_cast<int>(has_asset), modelType.c_str(), quantization.c_str());

    // Asset id only: name-only detection (no filesystem).
    if (!has_dir && has_asset) {
        const std::string& assetName = *asset_name_opt;
        const std::string syntheticDir = std::string("m/") + assetName;
        result = DetectTtsModelFromFileList({}, syntheticDir, modelType, quantization);
        FillTtsDerivedCatalogMetadata(result, assetName);
        AppendCuratedTtsLanguageRowsIfEmpty(result, assetName);
        LOGI("DetectTtsModel: assetName-only path for %s", assetName.c_str());
        return result;
    }

    const std::string& modelDir = *model_dir_opt;

    if (!FileExists(modelDir) || !IsDirectory(modelDir)) {
        result.error = "TTS: Model directory does not exist or is not a directory: " + modelDir +
            model_detect::AccessDeniedHint(modelDir);
        LOGE("%s", result.error.c_str());
        return result;
    }

    const auto files = ListFilesRecursive(modelDir, 4);
    LOGI("DetectTtsModel: Found %zu files in %s", files.size(), modelDir.c_str());
    for (const auto& f : files) {
        LOGI("  file: %s (size=%llu)", f.path.c_str(), (unsigned long long)f.size);
    }

    model_detect::OnnxMetadataCache metadata;
    result = DetectTtsModelFromFiles(files, modelDir, modelType, quantization, metadata);

    if (has_asset) {
        FillTtsDerivedCatalogMetadata(result, *asset_name_opt);
        AppendCuratedTtsLanguageRowsIfEmpty(result, *asset_name_opt);
    } else {
        FillTtsDerivedCatalogMetadataUsingModelDirBasename(result, modelDir);
        const auto pos = modelDir.find_last_of("/\\");
        const std::string basename =
            (pos == std::string::npos) ? modelDir : modelDir.substr(pos + 1);
        AppendCuratedTtsLanguageRowsIfEmpty(result, basename);
    }

    if ((result.quantization.empty() || result.quantization == "unknown")) {
        std::string refModel = !result.paths.ttsModel.empty() ? result.paths.ttsModel :
                               (!result.paths.acousticModel.empty() ? result.paths.acousticModel :
                               (!result.paths.encoder.empty() ? result.paths.encoder : ""));
        if (!refModel.empty()) {
            std::string fileQuant = DeriveQuantization(model_detect::BaseName(refModel));
            if (fileQuant != "unknown") {
                result.quantization = fileQuant;
            }
        }
    }

    if (!result.ok) {
        if (!result.error.empty()) LOGE("%s", result.error.c_str());
        return result;
    }
    result.numSpeakers = ReadTtsSpeakerCount(result, metadata);
    LOGI("DetectTtsModel: tokens=%s, lexicon=%s, voices=%s",
         result.paths.tokens.c_str(), result.paths.lexicon.c_str(),
         result.paths.voices.c_str());
    LOGI("DetectTtsModel: selected kind=%d, ttsModel=%s",
         static_cast<int>(result.selectedKind), result.paths.ttsModel.c_str());
    LOGI("DetectTtsModel: detection OK for %s", modelDir.c_str());
    return result;
}

// Test-only: used by host-side model_detect_test; not used in production (Android/iOS use DetectTtsModel).
TtsDetectResult DetectTtsModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::string& quantization
) {
    TtsDetectResult result;
    if (modelDir.empty()) {
        result.error = "TTS: Model directory is empty";
        return result;
    }
    model_detect::OnnxMetadataCache metadata;
    return DetectTtsModelFromFiles(files, modelDir, modelType, quantization, metadata);
}

} // namespace sherpaonnx
