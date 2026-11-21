#include "model_language_catalog.h"

#include "model_language_catalog.inc.h"
#include "sherpa-onnx-catalog-metadata.h"

#include <algorithm>
#include <cctype>

namespace sherpaonnx {
namespace {

const char* TtsKindToModelType(TtsModelKind kind) {
    switch (kind) {
        case TtsModelKind::kVits: return "vits";
        case TtsModelKind::kMatcha: return "matcha";
        case TtsModelKind::kKokoro: return "kokoro";
        case TtsModelKind::kKitten: return "kitten";
        case TtsModelKind::kPocket: return "pocket";
        case TtsModelKind::kZipvoice: return "zipvoice";
        case TtsModelKind::kSupertonic: return "supertonic";
        default: return "";
    }
}

const char* SttKindToModelType(SttModelKind kind) {
    switch (kind) {
        case SttModelKind::kSenseVoice: return "sense_voice";
        case SttModelKind::kWhisper: return "whisper";
        case SttModelKind::kFunAsrNano: return "funasr_nano";
        case SttModelKind::kQwen3Asr: return "qwen3_asr";
        case SttModelKind::kCohereTranscribe: return "cohere_transcribe";
        case SttModelKind::kMoonshine: return "moonshine";
        case SttModelKind::kMoonshineV2: return "moonshine_v2";
        case SttModelKind::kDolphin: return "dolphin";
        case SttModelKind::kCanary: return "canary";
        default: return "";
    }
}

const char* AlignmentKindToModelType(AlignmentModelKind kind) {
    switch (kind) {
        case AlignmentModelKind::kWav2Vec2: return "wav2vec2";
        default: return "";
    }
}

const char* OcrKindToModelType(OcrModelKind kind) {
    if (kind == OcrModelKind::kUnknown) return "";
    return OcrModelKindToLiteral(kind);
}

std::string InferOcrModelTypeFromKey(const std::string& modelKey) {
    if (modelKey.empty()) {
        return {};
    }
    std::string lower;
    lower.reserve(modelKey.size());
    for (unsigned char c : modelKey) {
        lower.push_back(static_cast<char>(std::tolower(c)));
    }
    if (lower.find("nemotron_parse") != std::string::npos ||
        lower.find("nemotron-parse") != std::string::npos ||
        lower.find("nemotron-3.5-parse") != std::string::npos) {
        return "nemotron_parse";
    }
    if (lower.find("docvlm") != std::string::npos ||
        lower.find("doc-vlm") != std::string::npos ||
        lower.find("doc_vlm") != std::string::npos ||
        lower.find("granite-docling") != std::string::npos ||
        lower.find("docling") != std::string::npos) {
        return "doc_vlm";
    }
    if (lower.find("paddleocr_vl") != std::string::npos ||
        lower.find("paddleocr-vl") != std::string::npos) {
        return "paddleocr_vl";
    }
    if (lower.find("ppocr") != std::string::npos ||
        lower.find("paddleocr") != std::string::npos ||
        lower.find("pp-ocr") != std::string::npos) {
        return "ppocr";
    }
    if (lower.find("doctr") != std::string::npos ||
        lower.find("onnxtr") != std::string::npos ||
        lower.find("doc-tr") != std::string::npos ||
        lower.find("doc_tr") != std::string::npos) {
        return "doctr";
    }
    return {};
}


void AppendUniqueRows(
    std::vector<PublicLanguageRow>& derivedLanguages,
    const std::vector<PublicLanguageRow>& rows) {
    for (const auto& row : rows) {
        if (row.iso6391Hint.empty()) {
            continue;
        }
        const auto it = std::find_if(
            derivedLanguages.begin(),
            derivedLanguages.end(),
            [&row](const PublicLanguageRow& existing) {
                return existing.iso6391Hint == row.iso6391Hint &&
                       existing.id == row.id;
            });
        if (it == derivedLanguages.end()) {
            derivedLanguages.push_back(row);
        }
    }
}

const std::vector<PublicLanguageRow>& CuratedRows(
    ModelLanguageDomain domain,
    const std::string& modelType,
    const std::string& modelKey) {
    using namespace model_language_catalog;
    if (domain == ModelLanguageDomain::kTts) {
        if (modelType == "supertonic") {
            return TtsSupertonicRows(modelKey);
        }
        return TtsSimpleRows(modelType);
    }
    if (domain == ModelLanguageDomain::kAlignment) {
        // Pack-specific curated hints from modelKey (VoxPopuli / MMS / XLSR).
        std::string lower = modelKey;
        for (char& c : lower) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (lower.find("voxpopuli") != std::string::npos) {
            static const std::vector<PublicLanguageRow> kVoxpopuli = {
                PublicLanguageRow{"de", "de"},
                PublicLanguageRow{"es", "es"},
                PublicLanguageRow{"fr", "fr"},
                PublicLanguageRow{"it", "it"},
            };
            return kVoxpopuli;
        }
        if (lower.find("mms") != std::string::npos &&
            (lower.find("forced-aligner") != std::string::npos ||
             lower.find("1130") != std::string::npos)) {
            static const std::vector<PublicLanguageRow> kMmsEmpty;
            return kMmsEmpty;
        }
        if (lower.find("xlsr") != std::string::npos ||
            lower.find("multilingual-56") != std::string::npos) {
            static const std::vector<PublicLanguageRow> kXlsrEmpty;
            return kXlsrEmpty;
        }
        return AlignmentRowsForModelType(modelType);
    }
    if (domain == ModelLanguageDomain::kOcr) {
        // Pack-first from OCR sources.csv embed; then family (ppocr) fallback.
        const auto& packRows =
            model_language_catalog::OcrPackRowsForModelKey(modelKey);
        if (!packRows.empty()) {
            return packRows;
        }
        return model_language_catalog::OcrRowsForModelType(modelType);
    }
    return SttRowsForModelType(modelType);
}

} // namespace

std::string InferAlignmentModelTypeFromKey(const std::string& modelKey) {
    if (modelKey.empty()) {
        return {};
    }
    std::string lower;
    lower.reserve(modelKey.size());
    for (unsigned char c : modelKey) {
        lower.push_back(static_cast<char>(std::tolower(c)));
    }
    // All current char-CTC packs share the wav2vec2 family (Omnilingual deferred).
    if (lower.find("wav2vec") != std::string::npos ||
        lower.find("960h") != std::string::npos ||
        lower.find("voxpopuli") != std::string::npos ||
        lower.find("xlsr") != std::string::npos ||
        lower.find("multilingual-56") != std::string::npos ||
        (lower.find("mms") != std::string::npos &&
         (lower.find("forced-aligner") != std::string::npos ||
          lower.find("1130") != std::string::npos))) {
        return "wav2vec2";
    }
    return {};
}

void UpgradeModelOptionIdsForType(
    const std::string& modelType,
    std::vector<PublicLanguageRow>& derivedLanguages) {
    if (modelType.empty()) {
        return;
    }
    for (auto& row : derivedLanguages) {
        row.id = model_language_catalog::ModelOptionIdForHint(modelType, row.iso6391Hint);
    }
}

void AppendCuratedLanguageRowsIfEmpty(
    ModelLanguageDomain domain,
    const std::string& modelType,
    const std::string& modelKey,
    bool detectOk,
    bool nameOnly,
    std::vector<PublicLanguageRow>& derivedLanguages,
    std::vector<DetectionSource>& detectionSources) {
    if (!derivedLanguages.empty() || modelType.empty()) {
        return;
    }
    if (!detectOk && !nameOnly) {
        return;
    }
    const auto& rows = CuratedRows(domain, modelType, modelKey);
    if (rows.empty()) {
        return;
    }
    AppendUniqueRows(derivedLanguages, rows);
    if (!derivedLanguages.empty()) {
        detectionSources.push_back(DetectionSource::kCuratedCatalog);
    }
}

namespace {

bool HasNameOnlySource(const std::vector<DetectionSource>& sources) {
    return std::find(sources.begin(), sources.end(), DetectionSource::kNameOnly) !=
           sources.end();
}

/** Last fallback: the language of a single-language corpus the name mentions. */
void AppendCorpusLanguageRowsIfEmpty(
    const std::string& modelKey,
    bool detectOk,
    bool nameOnly,
    std::vector<PublicLanguageRow>& derivedLanguages) {
    if (!derivedLanguages.empty() || (!detectOk && !nameOnly)) {
        return;
    }
    for (const auto& hint : DeriveCorpusLanguagesFromModelId(modelKey)) {
        derivedLanguages.push_back(PublicLanguageRow{hint, hint});
    }
}

} // namespace

void AppendCuratedTtsLanguageRowsIfEmpty(
    TtsDetectResult& result,
    const std::string& modelKey) {
    const bool nameOnly = HasNameOnlySource(result.detectionSources);
    const char* modelType = TtsKindToModelType(result.selectedKind);
    if (modelType[0] != '\0') {
        UpgradeModelOptionIdsForType(modelType, result.derivedLanguages);
        AppendCuratedLanguageRowsIfEmpty(
            ModelLanguageDomain::kTts,
            modelType,
            modelKey,
            result.ok,
            nameOnly,
            result.derivedLanguages,
            result.detectionSources);
    }
    AppendCorpusLanguageRowsIfEmpty(modelKey, result.ok, nameOnly, result.derivedLanguages);
}

void AppendCuratedSttLanguageRowsIfEmpty(
    SttDetectResult& result,
    const std::string& modelKey) {
    const bool nameOnly = HasNameOnlySource(result.detectionSources);
    // Pack-specific rows first: packs of one model type can differ (Parakeet v2 is
    // English, v3 covers 25 languages), and many types have no type-wide rows.
    if (result.derivedLanguages.empty() && (result.ok || nameOnly)) {
        const auto& packRows = model_language_catalog::SttPackRowsForModelKey(modelKey);
        if (!packRows.empty()) {
            AppendUniqueRows(result.derivedLanguages, packRows);
            result.detectionSources.push_back(DetectionSource::kCuratedCatalog);
        }
    }
    const char* modelType = SttKindToModelType(result.selectedKind);
    if (modelType[0] != '\0') {
        UpgradeModelOptionIdsForType(modelType, result.derivedLanguages);
        AppendCuratedLanguageRowsIfEmpty(
            ModelLanguageDomain::kStt,
            modelType,
            modelKey,
            result.ok,
            nameOnly,
            result.derivedLanguages,
            result.detectionSources);
    }
    AppendCorpusLanguageRowsIfEmpty(modelKey, result.ok, nameOnly, result.derivedLanguages);
}


void AppendCuratedAlignmentLanguageRowsIfEmpty(
    AlignmentDetectResult& result,
    const std::string& modelKey) {
    std::string modelType = AlignmentKindToModelType(result.selectedKind);
    if (modelType.empty()) {
        modelType = InferAlignmentModelTypeFromKey(modelKey);
    }
    if (modelType.empty()) {
        return;
    }
    AppendCuratedLanguageRowsIfEmpty(
        ModelLanguageDomain::kAlignment,
        modelType,
        modelKey,
        result.ok,
        HasNameOnlySource(result.detectionSources),
        result.derivedLanguages,
        result.detectionSources);
}

void AppendCuratedOcrLanguageRowsIfEmpty(
    OcrDetectResult& result,
    const std::string& modelKey) {
    std::string modelType = OcrKindToModelType(result.selectedKind);
    if (modelType.empty()) {
        modelType = InferOcrModelTypeFromKey(modelKey);
    }
    if (modelType.empty()) {
        return;
    }
    AppendCuratedLanguageRowsIfEmpty(
        ModelLanguageDomain::kOcr,
        modelType,
        modelKey,
        result.ok,
        HasNameOnlySource(result.detectionSources),
        result.derivedLanguages,
        result.detectionSources);
}

void ApplyCuratedSpeakerEmbeddingLanguageRows(
    SpeakerEmbeddingDetectResult& result,
    const std::string& modelKey) {
    if (modelKey.empty()) {
        return;
    }
    const auto& rows =
        model_language_catalog::SpeakerEmbeddingPackRowsForModelKey(modelKey);
    if (rows.empty()) {
        return;
    }
    result.derivedLanguages = rows;
    if (std::find(
            result.detectionSources.begin(),
            result.detectionSources.end(),
            DetectionSource::kCuratedCatalog) == result.detectionSources.end()) {
        result.detectionSources.push_back(DetectionSource::kCuratedCatalog);
    }
}

void ApplyCuratedDiarizationLanguageRows(
    DiarizationDetectResult& result,
    const std::string& modelKey) {
    if (modelKey.empty()) {
        return;
    }
    const auto& rows =
        model_language_catalog::DiarizationPackRowsForModelKey(modelKey);
    if (rows.empty()) {
        return;
    }
    result.derivedLanguages = rows;
    if (std::find(
            result.detectionSources.begin(),
            result.detectionSources.end(),
            DetectionSource::kCuratedCatalog) == result.detectionSources.end()) {
        result.detectionSources.push_back(DetectionSource::kCuratedCatalog);
    }
}

} // namespace sherpaonnx
