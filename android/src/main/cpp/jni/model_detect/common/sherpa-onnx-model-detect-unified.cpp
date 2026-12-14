/**
 * sherpa-onnx-model-detect-unified.cpp
 *
 * Unified model detection: runs domain detectors in fixed order (first hit wins).
 */
#include "sherpa-onnx-model-detect-unified.h"

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-path-fill.h"

#include <algorithm>

namespace sherpaonnx {
namespace {

const char* kModelTypeAuto = "auto";

bool HasDetectInput(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name) {
    const bool hasDir = model_dir.has_value() && !model_dir->empty();
    const bool hasAsset = asset_name.has_value() && !asset_name->empty();
    return hasDir || hasAsset;
}

void CopyDetectionSources(
    UnifiedModelDetectResult& out,
    const std::vector<DetectionSource>& sources) {
    out.detectionSources.clear();
    out.detectionSources.reserve(sources.size());
    for (DetectionSource s : sources) {
        out.detectionSources.emplace_back(DetectionSourceToLiteral(s));
    }
}

bool IsHit(const std::string& modelType) {
    return !modelType.empty() && modelType != "unknown";
}

bool HasNameOnlyDetectionSource(const std::vector<DetectionSource>& sources) {
    return std::find(sources.begin(), sources.end(), DetectionSource::kNameOnly) !=
           sources.end();
}

/** Full file scan: ok=true. Name-only catalog hints: ok=false but kind inferred. */
bool IsCatalogDetectHit(
    bool ok,
    const std::string& modelType,
    const std::vector<DetectionSource>& sources) {
    if (!IsHit(modelType)) {
        return false;
    }
    if (ok) {
        return true;
    }
    return HasNameOnlyDetectionSource(sources);
}

UnifiedModelDetectResult MakeHit(
    const char* category,
    const std::string& modelType,
    const std::vector<PublicLanguageRow>& languages,
    const std::string& quantization,
    const std::string& sizeTier,
    bool isStreaming,
    bool isHardwareSpecificUnsupported,
    const std::vector<DetectedModel>& detectedModels,
    const std::vector<DetectionSource>& detectionSources,
    const std::map<std::string, std::string>& paths,
    const std::string& error) {
    UnifiedModelDetectResult out;
    out.matched = true;
    out.category = category;
    out.success = true;
    out.modelType = modelType;
    out.languages = languages;
    out.quantization = quantization;
    out.sizeTier = sizeTier;
    out.isStreaming = isStreaming;
    out.isHardwareSpecificUnsupported = isHardwareSpecificUnsupported;
    out.detectedModels = detectedModels;
    CopyDetectionSources(out, detectionSources);
    out.paths = paths;
    out.error = error;
    return out;
}

UnifiedModelDetectResult DetectModelInternal(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& quantization = "") {
    UnifiedModelDetectResult miss;
    if (!HasDetectInput(model_dir, asset_name)) {
        return miss;
    }

    const std::string modelType = kModelTypeAuto;

    // `decoder_model_merged.onnx` contains the token "model", so enhancement
    // (gtcrn) and speaker embedding accept a granite octet as a generic ONNX.
    // A successful doc_vlm detect wins over that hit. Packs without the octet
    // stay on the detector that matched. Same rule as the phase-4 STT override.
    auto preferOcrVlm = [&](UnifiedModelDetectResult hit) {
        if (hit.category == "ocr") {
            return hit;
        }
        OcrDetectResult ocr =
            DetectOcrModel(model_dir, asset_name, modelType, quantization);
        if (!ocr.ok || !IsOcrVlmKind(ocr.selectedKind)) {
            return hit;
        }
        return MakeHit(
            "ocr",
            OcrModelKindToString(ocr.selectedKind),
            ocr.derivedLanguages,
            ocr.quantization,
            ocr.sizeTier,
            false,
            false,
            ocr.detectedModels,
            ocr.detectionSources,
            OcrModelPathsToStringMap(ocr.paths),
            ocr.error);
    };

    TtsDetectResult tts = DetectTtsModel(model_dir, asset_name, modelType, quantization);
    const std::string ttsType = TtsModelKindToString(tts.selectedKind);
    if (IsCatalogDetectHit(tts.ok, ttsType, tts.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "tts",
            ttsType,
            tts.derivedLanguages,
            tts.quantization,
            tts.sizeTier,
            true,
            false,
            tts.detectedModels,
            tts.detectionSources,
            TtsModelPathsToStringMap(tts.paths),
            tts.error));
    }

    // KWS is structurally an online transducer, so it must claim keyword packs
    // before the generic STT detector sees encoder/decoder/joiner/tokens.
    KwsDetectResult kws =
        DetectKwsModel(model_dir, asset_name, modelType, quantization);
    const std::string kwsType = KwsModelKindToString(kws.selectedKind);
    if (IsCatalogDetectHit(kws.ok, kwsType, kws.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "kws",
            kwsType,
            kws.derivedLanguages,
            kws.quantization,
            "",
            kws.isStreaming,
            false,
            kws.detectedModels,
            kws.detectionSources,
            KwsModelPathsToStringMap(kws.paths),
            kws.error));
    }

    // Audio tagging zipformer packs include "zipformer" in the folder name and
    // would otherwise be claimed as STT transducers in name-only catalog mode.
    AudioTaggingDetectResult audioTagging =
        DetectAudioTaggingModel(model_dir, asset_name, modelType, quantization);
    const std::string audioTaggingType =
        AudioTaggingModelKindToString(audioTagging.selectedKind);
    if (IsCatalogDetectHit(
            audioTagging.ok, audioTaggingType, audioTagging.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "audiotagging",
            audioTaggingType,
            audioTagging.derivedLanguages,
            audioTagging.quantization,
            "",
            false,
            false,
            audioTagging.detectedModels,
            audioTagging.detectionSources,
            AudioTaggingModelPathsToStringMap(audioTagging.paths),
            audioTagging.error));
    }

    SttDetectResult stt = DetectSttModel(
        model_dir, asset_name, modelType, quantization, false);
    const std::string sttType = SttModelKindToString(stt.selectedKind);
    if (IsCatalogDetectHit(stt.ok, sttType, stt.detectionSources)) {
        UnifiedModelDetectResult sttHit = MakeHit(
            "stt",
            sttType,
            stt.derivedLanguages,
            stt.quantization,
            "",
            stt.isStreaming,
            stt.isHardwareSpecificUnsupported,
            stt.detectedModels,
            stt.detectionSources,
            SttModelPathsToStringMap(stt.paths),
            stt.error);
        sttHit.qnn = stt.qnn;
        return preferOcrVlm(std::move(sttHit));
    }

    VadDetectResult vad = DetectVadModel(model_dir, asset_name, modelType, quantization);
    const std::string vadType = VadModelKindToString(vad.selectedKind);
    if (IsCatalogDetectHit(vad.ok, vadType, vad.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "vad",
            vadType,
            vad.derivedLanguages,
            vad.quantization,
            "",
            vad.isStreaming,
            false,
            vad.detectedModels,
            vad.detectionSources,
            VadModelPathsToStringMap(vad.paths),
            vad.error));
    }

    PunctuationDetectResult punctuation =
        DetectPunctuationModel(model_dir, asset_name, modelType, quantization);
    const std::string punctuationType =
        PunctuationModelKindToString(punctuation.selectedKind);
    if (IsCatalogDetectHit(
            punctuation.ok, punctuationType, punctuation.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "punctuation",
            punctuationType,
            punctuation.derivedLanguages,
            punctuation.quantization,
            "",
            punctuation.isStreaming,
            false,
            punctuation.detectedModels,
            punctuation.detectionSources,
            PunctuationModelPathsToStringMap(punctuation.paths),
            punctuation.error));
    }

    EnhancementDetectResult enhancement =
        DetectEnhancementModel(model_dir, asset_name, modelType, quantization);
    const std::string enhancementType =
        EnhancementModelKindToString(enhancement.selectedKind);
    if (IsCatalogDetectHit(
            enhancement.ok, enhancementType, enhancement.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "enhancement",
            enhancementType,
            enhancement.derivedLanguages,
            enhancement.quantization,
            "",
            enhancement.isStreaming,
            false,
            enhancement.detectedModels,
            enhancement.detectionSources,
            EnhancementModelPathsToStringMap(enhancement.paths),
            enhancement.error));
    }

    SeparationDetectResult separation =
        DetectSeparationModel(model_dir, asset_name, modelType, quantization);
    const std::string separationType =
        SeparationModelKindToString(separation.selectedKind);
    if (IsCatalogDetectHit(
            separation.ok, separationType, separation.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "separation",
            separationType,
            separation.derivedLanguages,
            separation.quantization,
            "",
            false,
            false,
            separation.detectedModels,
            separation.detectionSources,
            SeparationModelPathsToStringMap(separation.paths),
            separation.error));
    }

    SpeakerEmbeddingDetectResult speakerEmbedding =
        DetectSpeakerEmbeddingModel(model_dir, asset_name, modelType, quantization);
    const std::string speakerEmbeddingType =
        SpeakerEmbeddingModelKindToString(speakerEmbedding.selectedKind);
    if (IsCatalogDetectHit(
            speakerEmbedding.ok,
            speakerEmbeddingType,
            speakerEmbedding.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "speakerEmbedding",
            speakerEmbeddingType,
            speakerEmbedding.derivedLanguages,
            speakerEmbedding.quantization,
            "",
            speakerEmbedding.isStreaming,
            false,
            speakerEmbedding.detectedModels,
            speakerEmbedding.detectionSources,
            SpeakerEmbeddingModelPathsToStringMap(speakerEmbedding.paths),
            speakerEmbedding.error));
    }

    DiarizationDetectResult diarization =
        DetectDiarizationModel(model_dir, asset_name, modelType, quantization);
    const std::string diarizationType =
        DiarizationModelKindToString(diarization.selectedKind);
    if (IsCatalogDetectHit(
            diarization.ok, diarizationType, diarization.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "diarization",
            diarizationType,
            diarization.derivedLanguages,
            diarization.quantization,
            "",
            diarization.isStreaming,
            false,
            diarization.detectedModels,
            diarization.detectionSources,
            DiarizationModelPathsToStringMap(diarization.paths),
            diarization.error));
    }

    const bool hasAlignmentDir = model_dir.has_value() && !model_dir->empty();
    const bool hasAlignmentName = asset_name.has_value() && !asset_name->empty();
    if (hasAlignmentDir || hasAlignmentName) {
        // A directory is scanned; a catalog asset name is detected by its name.
        AlignmentDetectResult alignment = hasAlignmentDir
            ? DetectAlignmentModel(*model_dir, modelType, quantization)
            : DetectAlignmentModelFromName(*asset_name, modelType, quantization);
        const std::string alignmentType =
            AlignmentModelKindToString(alignment.selectedKind);
        if (IsCatalogDetectHit(
                alignment.ok, alignmentType, alignment.detectionSources)) {
            return preferOcrVlm(MakeHit(
                "alignment",
                alignmentType,
                alignment.derivedLanguages,
                alignment.quantization,
                "",
                false,
                false,
                alignment.detectedModels,
                alignment.detectionSources,
                AlignmentModelPathsToStringMap(alignment.paths),
                alignment.error));
        }
    }

    OcrDetectResult ocr =
        DetectOcrModel(model_dir, asset_name, modelType, quantization);
    const std::string ocrType = OcrModelKindToString(ocr.selectedKind);
    if (IsCatalogDetectHit(ocr.ok, ocrType, ocr.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "ocr",
            ocrType,
            ocr.derivedLanguages,
            ocr.quantization,
            ocr.sizeTier,
            false,
            false,
            ocr.detectedModels,
            ocr.detectionSources,
            OcrModelPathsToStringMap(ocr.paths),
            ocr.error));
    }

    LanguageIdDetectResult languageId =
        DetectLanguageIdModel(model_dir, asset_name, modelType, quantization);
    const std::string languageIdType =
        LanguageIdModelKindToString(languageId.selectedKind);
    if (IsCatalogDetectHit(
            languageId.ok, languageIdType, languageId.detectionSources)) {
        return preferOcrVlm(MakeHit(
            "languageId",
            languageIdType,
            languageId.derivedLanguages,
            languageId.quantization,
            "",
            false,
            false,
            languageId.detectedModels,
            languageId.detectionSources,
            LanguageIdModelPathsToStringMap(languageId.paths),
            languageId.error));
    }

    return miss;
}

}  // namespace

UnifiedModelDetectResult DetectModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& quantization) {
    return DetectModelInternal(model_dir, asset_name, quantization);
}

std::vector<UnifiedModelDetectResult> DetectModelsBatch(
    const std::vector<UnifiedModelDetectInput>& inputs) {
    std::vector<UnifiedModelDetectResult> results;
    results.reserve(inputs.size());
    for (const auto& input : inputs) {
        results.push_back(DetectModelInternal(input.model_dir, input.asset_name, input.quantization));
    }
    return results;
}

}  // namespace sherpaonnx
