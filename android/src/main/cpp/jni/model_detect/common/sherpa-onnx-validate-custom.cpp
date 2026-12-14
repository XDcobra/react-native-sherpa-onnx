#include "sherpa-onnx-validate-custom.h"

#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-model-path-fill.h"
#include "sherpa-onnx-validate-alignment.h"
#include "sherpa-onnx-validate-ocr.h"
#include "sherpa-onnx-validate-slid.h"
#include "sherpa-onnx-validate-kws.h"
#include "sherpa-onnx-validate-audio-tagging.h"
#include "sherpa-onnx-validate-enhancement.h"
#include "sherpa-onnx-validate-separation.h"
#include "sherpa-onnx-validate-speaker-embedding.h"
#include "sherpa-onnx-validate-diarization.h"
#include "sherpa-onnx-validate-punctuation.h"
#include "sherpa-onnx-validate-stt.h"
#include "sherpa-onnx-validate-online-stt.h"
#include "sherpa-onnx-stt-qnn.h"
#include "sherpa-onnx-validate-tts.h"
#include "sherpa-onnx-validate-vad.h"

namespace sherpaonnx {
namespace {

using model_detect::ToLower;

CustomModelValidationResult FromValidation(
    bool ok,
    const std::vector<std::string>& missingRequired,
    const std::string& error
) {
    CustomModelValidationResult out;
    out.ok = ok;
    out.missingRequired = missingRequired;
    out.error = error;
    return out;
}

CustomModelPathRequirements FromSpecs(const std::vector<CustomPathFieldSpec>& specs) {
    CustomModelPathRequirements out;
    out.fields = specs;
    return out;
}

}  // namespace

CustomModelValidationResult ValidateCustomModelPaths(
    const std::string& category,
    const std::string& modelType,
    const std::map<std::string, std::string>& paths,
    const std::string& contextLabel
) {
    const std::string cat = ToLower(category);

    if (cat == "stt") {
        const SttModelKind kind = ParseSttModelType(modelType);
        if (kind == SttModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom STT model type: " + modelType
            );
        }
        SttModelPaths sttPaths;
        FillSttModelPathsFromStringMap(paths, sttPaths);
        const auto vr = ValidateSttPaths(kind, sttPaths, contextLabel);
        if (vr.ok && !sttPaths.qnn.Empty()) {
            // QNN context binaries must exist as files: checked before any create.
            const std::string files = CheckSttQnnFiles(SttQnnRoles(kind), sttPaths.qnn);
            if (!files.empty()) return FromValidation(false, {}, files);
        }
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "stt_streaming") {
        const OnlineSttModelKind kind = ParseOnlineSttModelType(modelType);
        if (kind == OnlineSttModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom streaming STT model type: " + modelType
            );
        }
        OnlineSttModelPaths onlinePaths;
        FillOnlineSttModelPathsFromStringMap(paths, onlinePaths);
        const auto vr = ValidateOnlineSttPaths(kind, onlinePaths, contextLabel);
        if (vr.ok && !onlinePaths.qnn.Empty()) {
            const std::string files = CheckSttQnnFiles(OnlineSttQnnRoles(kind), onlinePaths.qnn);
            if (!files.empty()) return FromValidation(false, {}, files);
        }
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "tts") {
        const TtsModelKind kind = ParseTtsModelType(modelType);
        if (kind == TtsModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom TTS model type: " + modelType
            );
        }
        TtsModelPaths ttsPaths;
        FillTtsModelPathsFromStringMap(paths, ttsPaths);
        const auto vr = ValidateTtsPaths(kind, ttsPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "vad") {
        const VadModelKind kind = ParseVadModelType(modelType);
        if (kind == VadModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom VAD model type: " + modelType
            );
        }
        VadModelPaths vadPaths;
        FillVadModelPathsFromStringMap(paths, vadPaths);
        const auto vr = ValidateVadPaths(kind, vadPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "enhancement") {
        const EnhancementModelKind kind = ParseEnhancementModelType(modelType);
        if (kind == EnhancementModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom enhancement model type: " + modelType
            );
        }
        EnhancementModelPaths enhancementPaths;
        FillEnhancementModelPathsFromStringMap(paths, enhancementPaths);
        const auto vr = ValidateEnhancementPaths(kind, enhancementPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "separation") {
        const SeparationModelKind kind = ParseSeparationModelType(modelType);
        if (kind == SeparationModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom separation model type: " + modelType
            );
        }
        SeparationModelPaths separationPaths;
        FillSeparationModelPathsFromStringMap(paths, separationPaths);
        const auto vr = ValidateSeparationPaths(kind, separationPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "speakerembedding" || cat == "speaker_embedding") {
        const SpeakerEmbeddingModelKind kind =
            ParseSpeakerEmbeddingModelType(modelType);
        if (kind == SpeakerEmbeddingModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom speaker embedding model type: " + modelType
            );
        }
        SpeakerEmbeddingModelPaths speakerEmbeddingPaths;
        FillSpeakerEmbeddingModelPathsFromStringMap(paths, speakerEmbeddingPaths);
        const auto vr = ValidateSpeakerEmbeddingPaths(
            kind,
            speakerEmbeddingPaths,
            contextLabel
        );
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "diarization") {
        const DiarizationModelKind kind = ParseDiarizationModelType(modelType);
        if (kind == DiarizationModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom diarization model type: " + modelType
            );
        }
        DiarizationModelPaths diarizationPaths;
        FillDiarizationModelPathsFromStringMap(paths, diarizationPaths);
        const auto vr = ValidateDiarizationPaths(kind, diarizationPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "punctuation") {
        const PunctuationModelKind kind = ParsePunctuationModelType(modelType);
        if (kind == PunctuationModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom punctuation model type: " + modelType
            );
        }
        PunctuationModelPaths punctuationPaths;
        FillPunctuationModelPathsFromStringMap(paths, punctuationPaths);
        const auto vr = ValidatePunctuationPaths(kind, punctuationPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "alignment") {
        const AlignmentModelKind kind = ParseAlignmentModelType(modelType);
        if (kind == AlignmentModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom alignment model type: " + modelType
            );
        }
        AlignmentModelPaths alignmentPaths;
        FillAlignmentModelPathsFromStringMap(paths, alignmentPaths);
        const auto vr = ValidateAlignmentPaths(kind, alignmentPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "ocr") {
        const OcrModelKind kind = ParseOcrModelType(modelType);
        if (kind == OcrModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom OCR model type: " + modelType
            );
        }
        OcrModelPaths ocrPaths;
        FillOcrModelPathsFromStringMap(paths, ocrPaths);
        const auto vr = ValidateOcrPaths(kind, ocrPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "languageid" || cat == "language_id" || cat == "slid") {
        const LanguageIdModelKind kind = ParseLanguageIdModelType(modelType);
        if (kind == LanguageIdModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom language identification model type: " + modelType
            );
        }
        LanguageIdModelPaths slidPaths;
        FillLanguageIdModelPathsFromStringMap(paths, slidPaths);
        const auto vr = ValidateLanguageIdPaths(kind, slidPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "kws") {
        const KwsModelKind kind = ParseKwsModelType(modelType);
        if (kind == KwsModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom KWS model type: " + modelType
            );
        }
        KwsModelPaths kwsPaths;
        FillKwsModelPathsFromStringMap(paths, kwsPaths);
        const auto vr = ValidateKwsPaths(kind, kwsPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    if (cat == "audiotagging" || cat == "audio_tagging") {
        const AudioTaggingModelKind kind = ParseAudioTaggingModelType(modelType);
        if (kind == AudioTaggingModelKind::kUnknown) {
            return FromValidation(
                false,
                {},
                "Unsupported custom audio tagging model type: " + modelType
            );
        }
        AudioTaggingModelPaths audioTaggingPaths;
        FillAudioTaggingModelPathsFromStringMap(paths, audioTaggingPaths);
        const auto vr =
            ValidateAudioTaggingPaths(kind, audioTaggingPaths, contextLabel);
        return FromValidation(vr.ok, vr.missingRequired, vr.error);
    }

    return FromValidation(
        false,
        {},
        "Unsupported custom model category: " + category
    );
}

CustomModelPathRequirements GetCustomModelPathRequirements(
    const std::string& category,
    const std::string& modelType
) {
    const std::string cat = ToLower(category);

    if (cat == "stt") {
        const SttModelKind kind = ParseSttModelType(modelType);
        if (kind == SttModelKind::kUnknown) return {};
        return FromSpecs(GetSttPathRequirements(kind));
    }
    if (cat == "stt_streaming") {
        const OnlineSttModelKind kind = ParseOnlineSttModelType(modelType);
        if (kind == OnlineSttModelKind::kUnknown) return {};
        return FromSpecs(GetOnlineSttPathRequirements(kind));
    }
    if (cat == "tts") {
        const TtsModelKind kind = ParseTtsModelType(modelType);
        if (kind == TtsModelKind::kUnknown) return {};
        return FromSpecs(GetTtsPathRequirements(kind));
    }
    if (cat == "vad") {
        const VadModelKind kind = ParseVadModelType(modelType);
        if (kind == VadModelKind::kUnknown) return {};
        return FromSpecs(GetVadPathRequirements(kind));
    }
    if (cat == "enhancement") {
        const EnhancementModelKind kind = ParseEnhancementModelType(modelType);
        if (kind == EnhancementModelKind::kUnknown) return {};
        return FromSpecs(GetEnhancementPathRequirements(kind));
    }
    if (cat == "separation") {
        const SeparationModelKind kind = ParseSeparationModelType(modelType);
        if (kind == SeparationModelKind::kUnknown) return {};
        return FromSpecs(GetSeparationPathRequirements(kind));
    }
    if (cat == "speakerembedding" || cat == "speaker_embedding") {
        const SpeakerEmbeddingModelKind kind =
            ParseSpeakerEmbeddingModelType(modelType);
        if (kind == SpeakerEmbeddingModelKind::kUnknown) return {};
        return FromSpecs(GetSpeakerEmbeddingPathRequirements(kind));
    }
    if (cat == "diarization") {
        const DiarizationModelKind kind = ParseDiarizationModelType(modelType);
        if (kind == DiarizationModelKind::kUnknown) return {};
        return FromSpecs(GetDiarizationPathRequirements(kind));
    }
    if (cat == "punctuation") {
        const PunctuationModelKind kind = ParsePunctuationModelType(modelType);
        if (kind == PunctuationModelKind::kUnknown) return {};
        return FromSpecs(GetPunctuationPathRequirements(kind));
    }
    if (cat == "alignment") {
        const AlignmentModelKind kind = ParseAlignmentModelType(modelType);
        if (kind == AlignmentModelKind::kUnknown) return {};
        return FromSpecs(GetAlignmentPathRequirements(kind));
    }
    if (cat == "ocr") {
        const OcrModelKind kind = ParseOcrModelType(modelType);
        if (kind == OcrModelKind::kUnknown) return {};
        return FromSpecs(GetOcrPathRequirements(kind));
    }
    if (cat == "languageid" || cat == "language_id" || cat == "slid") {
        const LanguageIdModelKind kind = ParseLanguageIdModelType(modelType);
        if (kind == LanguageIdModelKind::kUnknown) return {};
        return FromSpecs(GetLanguageIdPathRequirements(kind));
    }
    if (cat == "kws") {
        const KwsModelKind kind = ParseKwsModelType(modelType);
        if (kind == KwsModelKind::kUnknown) return {};
        return FromSpecs(GetKwsPathRequirements(kind));
    }
    if (cat == "audiotagging" || cat == "audio_tagging") {
        const AudioTaggingModelKind kind = ParseAudioTaggingModelType(modelType);
        if (kind == AudioTaggingModelKind::kUnknown) return {};
        return FromSpecs(GetAudioTaggingPathRequirements(kind));
    }

    return {};
}

}  // namespace sherpaonnx
