#ifndef SHERPA_ONNX_MODEL_DETECT_H
#define SHERPA_ONNX_MODEL_DETECT_H

#include "sherpa-onnx-common.h"
#include "sherpa-onnx-model-detect-helper.h"
#include <optional>
#include <map>
#include <string>
#include <vector>

namespace sherpaonnx {

/** Public language row: filter hint + modelOptions / API id (from catalog SSOT). */
struct PublicLanguageRow {
    std::string iso6391Hint;
    std::string id;
};

inline bool operator==(const PublicLanguageRow& a, const PublicLanguageRow& b) {
    return a.iso6391Hint == b.iso6391Hint && a.id == b.id;
}

enum class SttModelKind {
    kUnknown,
    kTransducer,
    kNemoTransducer,
    kParaformer,
    kNemoCtc,
    kWenetCtc,
    kSenseVoice,
    kZipformerCtc,
    kWhisper,
    kFunAsrNano,
    kQwen3Asr,
    kCohereTranscribe,
    kFireRedAsr,
    kMoonshine,
    kMoonshineV2,
    kDolphin,
    kCanary,
    kOmnilingual,
    kMedAsr,
    kTeleSpeechCtc,
    kToneCtc
};

/** Parse public model type string to {@link SttModelKind}. Returns kUnknown when unrecognized. */
SttModelKind ParseSttModelType(const std::string& modelType);

enum class TtsModelKind {
    kUnknown,
    kVits,
    kMatcha,
    kKokoro,
    kKitten,
    kPocket,
    kZipvoice,
    kSupertonic
};

/** Traces how model kind was chosen; shared across all features (TTS, Alignment, etc.).
 *  Serialized to JS as stable string literals (see DetectionSourceToLiteral). */
enum class DetectionSource {
    /** Recursive file listing was used (non-empty file vector). */
    kFileListing,
    /** Directory basename contained a known type token and that drove selection in auto mode. */
    kDirName,
    /** Default priority order among capabilities when folder name did not resolve. */
    kFallbackOrder,
    /** Caller passed an explicit modelType string (not "auto"). */
    kExplicitModelType,
    /** files vector was empty: name-only heuristics only; no path validation. */
    kNameOnly,
    /** Curated language catalog when folder/name heuristics returned no tags. */
    kCuratedCatalog,
};

/** Stable literals for JNI / NSDictionary / TypeScript (must match src/types/modelDetect.ts). */
inline const char* DetectionSourceToLiteral(DetectionSource s) {
    switch (s) {
        case DetectionSource::kFileListing: return "fileListing";
        case DetectionSource::kDirName: return "dirName";
        case DetectionSource::kFallbackOrder: return "fallbackOrder";
        case DetectionSource::kExplicitModelType: return "explicitModelType";
        case DetectionSource::kNameOnly: return "nameOnly";
        case DetectionSource::kCuratedCatalog: return "curatedCatalog";
    }
    return "fileListing";
}

enum class EnhancementModelKind {
    kUnknown,
    kGtcrn,
    kDpdfNet,
    kVoxLock
};

/** Offline=CT-Transformer (ct_transformer); online=CNN-BiLSTM (cnn_bilstm + bpe.vocab) per sherpa-onnx. */
enum class PunctuationModelKind {
    kUnknown,
    kCtTransformer,
    kCnnBilstm
};

enum class VadModelKind {
    kUnknown,
    kSileroVad,
    kTenVad
};

enum class AlignmentModelKind {
    kUnknown,
    kWav2Vec2
};

/** Offline OCR families: ppocr, doctr, doc_vlm, nemotron_parse, paddleocr_vl. */
enum class OcrModelKind {
    kUnknown,
    kPpocr,
    /** docTR / OnnxTR Det+Rec packs (`ocr_manifest.json`). */
    kDoctr,
    /** Granite-Docling packs: vision encoder, embed tokens, merged decoder, tokenizer, manifest. */
    kDocVlm,
    /** Nemotron-3.5-Parse: granite octet plus patch_embed + pos_embed.npy. */
    kNemotronParse,
    /** PaddleOCR-VL: vision_encoder + embedding + decoder (not embed_tokens / decoder_model_merged). */
    kPaddleocrVl
};

/** Canonical family token. Alias only `paddleocr-vl` (never bare `paddleocr`). */
inline OcrModelKind ParseOcrModelType(const std::string& modelType) {
    const std::string t = model_detect::ToLower(modelType);
    if (t == "paddleocr_vl" || t == "paddleocr-vl") {
        return OcrModelKind::kPaddleocrVl;
    }
    if (t == "ppocr" || t == "paddleocr" || t == "pp-ocr") {
        return OcrModelKind::kPpocr;
    }
    if (t == "nemotron_parse" || t == "nemotron-parse") {
        return OcrModelKind::kNemotronParse;
    }
    if (t == "doc_vlm" || t == "docvlm" || t == "doc-vlm" ||
        t == "granite-docling" || t == "docling") {
        return OcrModelKind::kDocVlm;
    }
    if (t == "doctr" || t == "onnxtr" || t == "doc-tr" || t == "doc_tr") {
        return OcrModelKind::kDoctr;
    }
    return OcrModelKind::kUnknown;
}

inline const char* OcrModelKindToLiteral(OcrModelKind kind) {
    switch (kind) {
        case OcrModelKind::kPpocr:
            return "ppocr";
        case OcrModelKind::kDoctr:
            return "doctr";
        case OcrModelKind::kDocVlm:
            return "doc_vlm";
        case OcrModelKind::kNemotronParse:
            return "nemotron_parse";
        case OcrModelKind::kPaddleocrVl:
            return "paddleocr_vl";
        default:
            return "unknown";
    }
}

inline bool IsOcrVlmKind(OcrModelKind kind) {
    return kind == OcrModelKind::kDocVlm || kind == OcrModelKind::kNemotronParse ||
           kind == OcrModelKind::kPaddleocrVl;
}

/** Offline source separation: Spleeter (vocals+accompaniment) or UVR (single MDX-Net ONNX). */
enum class SeparationModelKind {
    kUnknown,
    kSpleeter,
    kUvr
};

/** Speaker embedding extractors (WeSpeaker / 3D-Speaker / NeMo); release tag speaker-recongition-models. */
enum class SpeakerEmbeddingModelKind {
    kUnknown,
    kWespeaker,
    k3dSpeaker,
    kNemo
};

/** Speaker diarization packs (pyannote / ReVerb offline; sortformer streaming). */
enum class DiarizationModelKind {
    kUnknown,
    kPyannote,
    kReverb,
    kSortformer
};

/** Spoken language identification (Whisper multilingual). */
enum class LanguageIdModelKind {
    kUnknown,
    kWhisper
};

/** Keyword spotting uses an online Zipformer2 transducer. */
enum class KwsModelKind {
    kUnknown,
    kTransducer
};

/** Offline audio tagging (zipformer or CED) + class_labels_indices.csv. */
enum class AudioTaggingModelKind {
    kUnknown,
    kZipformer,
    kCed
};

/**
 * QNN context binaries of a speech recognizer, by role (customConfig keys qnnModel, qnnEncoder,
 * qnnPredictor, qnnDecoder, qnnJoiner). Which roles a model kind takes, and in which order, is the
 * one table of sherpa-onnx-stt-qnn.h. When any is set, the QNN set replaces the kind's ONNX files.
 */
struct SttQnnPaths {
    std::string model;
    std::string encoder;
    std::string predictor;
    std::string decoder;
    std::string joiner;
    bool Empty() const {
        return model.empty() && encoder.empty() && predictor.empty() && decoder.empty() && joiner.empty();
    }
};

struct SttModelPaths {
    std::string encoder;
    std::string decoder;
    std::string joiner;
    std::string paraformerModel;
    std::string ctcModel;
    std::string whisperEncoder;
    std::string whisperDecoder;
    std::string tokens;
    /** BPE vocabulary for hotwords tokenization (sentencepiece export bpe.vocab). Optional. */
    std::string bpeVocab;
    std::string funasrEncoderAdaptor;
    std::string funasrLlm;
    std::string funasrEmbedding;
    std::string funasrTokenizer;
    /** Qwen3-ASR: conv_frontend + encoder + decoder + tokenizer directory. */
    std::string qwen3ConvFrontend;
    std::string qwen3Encoder;
    std::string qwen3Decoder;
    std::string qwen3Tokenizer;
    /** Cohere Transcribe: encoder + decoder ONNX; tokens.txt in model_config.tokens. */
    std::string cohereEncoder;
    std::string cohereDecoder;
    // Moonshine
    std::string moonshinePreprocessor;
    std::string moonshineEncoder;
    std::string moonshineUncachedDecoder;
    std::string moonshineCachedDecoder;
    /** Moonshine v2: encoder + mergedDecoder (reuse moonshineEncoder for encoder path). */
    std::string moonshineMergedDecoder;
    // Dolphin, Omnilingual, MedAsr, TeleSpeech (single model each)
    std::string dolphinModel;
    std::string omnilingualModel;
    std::string medasrModel;
    std::string telespeechCtcModel;
    // FireRed ASR, Canary (encoder/decoder)
    std::string fireRedEncoder;
    std::string fireRedDecoder;
    std::string canaryEncoder;
    std::string canaryDecoder;
    /** QNN context binaries; when set, they replace the ONNX model files above (tokens stay). */
    SttQnnPaths qnn;
};

/** All candidate paths gathered before model kind selection (used by STT detection steps). */
struct SttCandidatePaths {
    /** The directory holds a QNN context-binary pack (the slots below then name its .bin files). */
    bool qnnPack = false;
    /**
     * The family of a multi-binary QNN pack as its files state it (predictor.bin: paraformer;
     * encoder.bin + decoder.bin with an info.txt window: Moonshine, without info.txt: Whisper);
     * kUnknown when the files do not decide (a transducer is decided by its joiner.bin).
     */
    SttModelKind qnnFamily = SttModelKind::kUnknown;
    std::string encoder;
    std::string decoder;
    std::string joiner;
    std::string paraformerModel;
    std::string ctcModel;
    std::string tokens;
    std::string bpeVocab;
    std::string funasrEncoderAdaptor;
    std::string funasrLlm;
    std::string funasrEmbedding;
    std::string funasrTokenizerDir;
    std::string qwen3ConvFrontend;
    std::string qwen3TokenizerDir;
    std::string moonshinePreprocessor;
    std::string moonshineEncoder;
    std::string moonshineUncachedDecoder;
    std::string moonshineCachedDecoder;
    std::string moonshineMergedDecoder;
    std::string encoderForV2;
};

/** Path hints derived from model directory name (isLikely* flags). */
struct SttPathHints {
    bool isLikelyNemo = false;
    bool isLikelyTdt = false;
    bool isLikelyWenetCtc = false;
    bool isLikelySenseVoice = false;
    bool isLikelyFunAsrNano = false;
    bool isLikelyQwen3Asr = false;
    /** Directory name contains cohere / cohere-transcribe (CohereLabs ASR). */
    bool isLikelyCohere = false;
    bool isLikelyZipformer = false;
    bool isLikelyMoonshine = false;
    bool isLikelyDolphin = false;
    bool isLikelyFireRedAsr = false;
    bool isLikelyCanary = false;
    bool isLikelyOmnilingual = false;
    bool isLikelyMedAsr = false;
    bool isLikelyTeleSpeech = false;
    bool isLikelyToneCtc = false;
    bool isLikelyParaformer = false;
    /** VAD (silero, ten-vad, etc.): not yet supported; when true, detection returns unsupported. */
    bool isLikelyVad = false;
    /** TDNN (keyword/yesno): not yet supported; when true, detection returns unsupported. */
    bool isLikelyTdnn = false;
};

/** Which model types are possible given paths and hints (has* flags). */
struct SttCapabilities {
    bool hasTransducer = false;
    bool hasWhisper = false;
    bool hasMoonshine = false;
    bool hasMoonshineV2 = false;
    bool hasParaformer = false;
    bool hasFunAsrNano = false;
    bool hasQwen3Asr = false;
    /** Encoder+decoder+tokens, no joiner, not Qwen3 — structural match for Cohere (explicit type). */
    bool hasCohereTranscribeLayout = false;
    /** Auto: layout + directory name suggests Cohere (excludes from Whisper). */
    bool hasCohereTranscribe = false;
    bool hasDolphin = false;
    bool hasFireRedAsr = false;
    /** True when dir name suggests Fire Red but only a single CTC/paraformer model (no encoder/decoder). Use zipformer_ctc. */
    bool hasFireRedCtc = false;
    bool hasCanary = false;
    bool hasOmnilingual = false;
    bool hasMedAsr = false;
    bool hasTeleSpeechCtc = false;
    bool hasToneCtc = false;
};

struct TtsModelPaths {
    std::string ttsModel;
    std::string tokens;
    std::string lexicon;
    std::string voices;
    std::string acousticModel;
    std::string vocoder;
    std::string encoder;
    std::string decoder;
    // Pocket TTS
    std::string lmFlow;
    std::string lmMain;
    std::string textConditioner;
    std::string vocabJson;
    std::string tokenScoresJson;
    // Supertonic TTS
    std::string durationPredictor;
    std::string textEncoder;
    std::string vectorEstimator;
    std::string ttsJson;
    std::string unicodeIndexer;
    std::string voiceStyle;
};

struct EnhancementModelPaths {
    std::string model;
    std::string enrollModel;
    std::string chunkModel;
};

struct SeparationModelPaths {
    /** Spleeter: vocals stem ONNX. */
    std::string vocals;
    /** Spleeter: accompaniment stem ONNX. */
    std::string accompaniment;
    /** UVR: single MDX-Net ONNX. */
    std::string model;
};

struct SpeakerEmbeddingModelPaths {
    /** Single embedding extractor ONNX (bare .onnx release assets). */
    std::string model;
};

struct DiarizationModelPaths {
    /** Segmentation / Diarization ONNX (prefer model.onnx over model.int8.onnx). */
    std::string model;
    /** Optional model metadata JSON (e.g. metadata.json for streaming Sortformer). */
    std::string metadata;
};

struct PunctuationModelPaths {
    /** OfflinePunctuationModelConfig.ct_transformer */
    std::string ct_transformer;
    /** OnlinePunctuationModelConfig.cnn_bilstm */
    std::string cnn_bilstm;
    /** OnlinePunctuationModelConfig.bpe_vocab */
    std::string bpe_vocab;
};

struct AlignmentModelPaths {
    std::string model;
    /** Optional sidecar char CTC vocabulary (HF vocab.json). Empty when absent. */
    std::string vocab;
};

struct OcrModelPaths {
    /** Text-detection ONNX (DB/DB++ style). */
    std::string det;
    /** Text-recognition ONNX (CRNN/SVTR style). */
    std::string rec;
    /** Optional orientation / angle classifier ONNX. */
    std::string cls;
    /** Recognition dictionary / character list (yml or txt) — ppocr. */
    std::string rec_dict;
    /** Family/vocab/preprocess manifest (`ocr_manifest.json`) — doctr and doc_vlm. */
    std::string manifest;
    /** doc_vlm: `vision_encoder.onnx`. */
    std::string vision_encoder;
    /** doc_vlm: `vision_encoder.onnx_data` (underscore, not `.onnx.data`). */
    std::string vision_encoder_data;
    /** doc_vlm: `embed_tokens.onnx`. */
    std::string embed_tokens;
    /** doc_vlm: `embed_tokens.onnx_data`. */
    std::string embed_tokens_data;
    /** paddleocr_vl: `embedding.onnx` (not embed_tokens). */
    std::string embedding;
    /** paddleocr_vl: `embedding.onnx_data`. */
    std::string embedding_data;
    /** doc_vlm: `decoder_model_merged.onnx`. paddleocr_vl: `decoder.onnx`. Key name is `decoder`. */
    std::string decoder;
    /** doc_vlm: `decoder_model_merged.onnx_data`. */
    std::string decoder_data;
    /** doc_vlm / nemotron_parse: `tokenizer.json`. */
    std::string tokenizer;
    /** nemotron_parse: `patch_embed.onnx`. */
    std::string patch_embed;
    /** nemotron_parse: `patch_embed.onnx_data` (optional when the graph is self-contained). */
    std::string patch_embed_data;
    /** nemotron_parse: `pos_embed.npy`. */
    std::string pos_embed;
};

struct LanguageIdModelPaths {
    std::string encoder;
    std::string decoder;
};

struct KwsModelPaths {
    std::string encoder;
    std::string decoder;
    std::string joiner;
    std::string tokens;
    std::string keywords;
};

struct AudioTaggingModelPaths {
    std::string model;
    std::string labels;
};

struct VadModelPaths {
    std::string model;
};

struct SttDetectResult {
    bool ok = false;
    /** True when online-streaming compatibility is confirmed (or heuristically inferred in name-only mode). */
    bool isStreaming = false;
    std::string error;
    /** True when detection failed because the model is for unsupported hardware (RK35xx, Ascend, CANN, etc.). */
    bool isHardwareSpecificUnsupported = false;
    std::vector<DetectedModel> detectedModels;
    SttModelKind selectedKind = SttModelKind::kUnknown;
    bool tokensRequired = true;
    SttModelPaths paths;
    /** Ordered trace of detection mechanisms (see DetectionSource). */
    std::vector<DetectionSource> detectionSources;
    /** Heuristic languages from asset/folder name (release id stem); not from model files. */
    std::vector<PublicLanguageRow> derivedLanguages;
    /** fp16, int8, int8-quantized, unknown — from asset/folder name heuristics. */
    std::string quantization;
    /**
     * Facts read from the files of a QNN context-binary pack (qnn-pack-info.h): socModel, socModelId,
     * binaryInfo, binaryInfoDetail, inputWindowSec, inputFrames, contextBinaries (',' joined). Only keys the files state; empty
     * when the directory holds no QNN context binary.
     */
    std::map<std::string, std::string> qnn;
};

struct TtsDetectResult {
    bool ok = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    TtsModelKind selectedKind = TtsModelKind::kUnknown;
    TtsModelPaths paths;
    /** Lexicon files detected on disk (id + path). Empty when not applicable. */
    std::vector<model_detect::LexiconCandidate> lexiconLanguages;
    /** Ordered trace of detection mechanisms (see DetectionSource). */
    std::vector<DetectionSource> detectionSources;
    /** Heuristic languages from asset/folder name (release id stem); not from lexicon files. */
    std::vector<PublicLanguageRow> derivedLanguages;
    /** fp16, int8, int8-quantized, unknown — from asset/folder name heuristics. */
    std::string quantization;
    /** tiny, small, medium, large, unknown — from asset/folder name heuristics. */
    std::string sizeTier;
    /**
     * Speaker count read from model files without loading the engine (ONNX
     * `n_speakers` metadata for vits/matcha/kokoro/kitten, `voice.bin` header for
     * supertonic). Same value as the engine's speaker count; -1 when unknown or
     * not applicable (zipvoice/pocket clone voices from reference audio).
     */
    int32_t numSpeakers = -1;
};

struct EnhancementDetectResult {
    bool ok = false;
    /** True when online-streaming compatibility is confirmed (or heuristically inferred in name-only mode). */
    bool isStreaming = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    EnhancementModelKind selectedKind = EnhancementModelKind::kUnknown;
    EnhancementModelPaths paths;
    /** Ordered trace of detection mechanisms (see DetectionSource). */
    std::vector<DetectionSource> detectionSources;
    /** Heuristic languages from asset/folder name; currently usually empty for enhancement. */
    std::vector<PublicLanguageRow> derivedLanguages;
    /** fp16, int8, int8-quantized, unknown — from asset/folder name heuristics. */
    std::string quantization;
};

struct SeparationDetectResult {
    bool ok = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    SeparationModelKind selectedKind = SeparationModelKind::kUnknown;
    SeparationModelPaths paths;
    std::vector<DetectionSource> detectionSources;
    std::vector<PublicLanguageRow> derivedLanguages;
    std::string quantization;
};

struct SpeakerEmbeddingDetectResult {
    bool ok = false;
    /** Always false: upstream has no streaming speaker-embedding extractor. */
    bool isStreaming = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    SpeakerEmbeddingModelKind selectedKind = SpeakerEmbeddingModelKind::kUnknown;
    SpeakerEmbeddingModelPaths paths;
    std::vector<DetectionSource> detectionSources;
    std::vector<PublicLanguageRow> derivedLanguages;
    std::string quantization;
};

struct DiarizationDetectResult {
    bool ok = false;
    /** Always false: upstream OfflineSpeakerDiarization is offline-only. */
    bool isStreaming = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    DiarizationModelKind selectedKind = DiarizationModelKind::kUnknown;
    DiarizationModelPaths paths;
    std::vector<DetectionSource> detectionSources;
    std::vector<PublicLanguageRow> derivedLanguages;
    std::string quantization;
};

struct PunctuationDetectResult {
    bool ok = false;
    /** True when the CNN-BiLSTM (online) layout is selected and the ORT online-compatibility
     *  preflight passes; false for offline CT-Transformer. Name-only or missing-file
     *  heuristics mirror enhancement detect behavior. */
    bool isStreaming = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    PunctuationModelKind selectedKind = PunctuationModelKind::kUnknown;
    PunctuationModelPaths paths;
    std::vector<DetectionSource> detectionSources;
    std::vector<PublicLanguageRow> derivedLanguages;
    std::string quantization;
};

struct AlignmentDetectResult {
    bool ok = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    AlignmentModelKind selectedKind = AlignmentModelKind::kUnknown;
    AlignmentModelPaths paths;
    /** Ordered trace of detection mechanisms (see DetectionSource). */
    std::vector<DetectionSource> detectionSources;
    /** Languages from folder heuristics and/or curated catalog (e.g. wav2vec2 → en). */
    std::vector<PublicLanguageRow> derivedLanguages;
    /** fp16, int8, int8-quantized, unknown — from folder name heuristics. */
    std::string quantization;
};

struct OcrDetectResult {
    bool ok = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    OcrModelKind selectedKind = OcrModelKind::kUnknown;
    OcrModelPaths paths;
    std::vector<DetectionSource> detectionSources;
    std::vector<PublicLanguageRow> derivedLanguages;
    std::string quantization;
    /** tiny / small / medium / large / unknown — from pack basename heuristics. */
    std::string sizeTier;
};

struct LanguageIdDetectResult {
    bool ok = false;
    /** Always false: upstream SpokenLanguageIdentification is offline-only. */
    bool isStreaming = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    LanguageIdModelKind selectedKind = LanguageIdModelKind::kUnknown;
    LanguageIdModelPaths paths;
    /** Ordered trace of detection mechanisms (see DetectionSource). */
    std::vector<DetectionSource> detectionSources;
    /** Heuristic / catalog languages (Whisper multilingual ~99 languages). */
    std::vector<PublicLanguageRow> derivedLanguages;
    std::string quantization;
};

struct KwsDetectResult {
    bool ok = false;
    /** True only after successful layout+zipformer2 guard, or name-only kind inference. */
    bool isStreaming = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    KwsModelKind selectedKind = KwsModelKind::kUnknown;
    KwsModelPaths paths;
    std::vector<DetectionSource> detectionSources;
    std::vector<PublicLanguageRow> derivedLanguages;
    std::string quantization;
};

struct AudioTaggingDetectResult {
    bool ok = false;
    /** Always false: upstream AudioTagging is offline-only. */
    bool isStreaming = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    AudioTaggingModelKind selectedKind = AudioTaggingModelKind::kUnknown;
    AudioTaggingModelPaths paths;
    std::vector<DetectionSource> detectionSources;
    std::vector<PublicLanguageRow> derivedLanguages;
    std::string quantization;
};

struct VadDetectResult {
    bool ok = false;
    /** True when online-streaming compatibility is confirmed (or heuristically inferred in name-only mode). */
    bool isStreaming = false;
    std::string error;
    std::vector<DetectedModel> detectedModels;
    VadModelKind selectedKind = VadModelKind::kUnknown;
    VadModelPaths paths;
    /** Ordered trace of detection mechanisms (see DetectionSource). */
    std::vector<DetectionSource> detectionSources;
    /** Heuristic languages from asset/folder name; usually empty for VAD. */
    std::vector<PublicLanguageRow> derivedLanguages;
    /** fp16, int8, int8-quantized, unknown — from asset/folder name heuristics. */
    std::string quantization;
};

/**
 * STT model detection. Pass at least one of `model_dir` or `asset_name`.
 * - `model_dir`: absolute path to extracted model (full file scan when directory exists).
 * - `asset_name`: release asset stem / folder basename (name-only detection when no directory).
 * When both are set, directory scan is used and derived catalog metadata uses `asset_name`.
 */
SttDetectResult DetectSttModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = "",
    bool debug = false
);

SttDetectResult DetectSttModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType,
    const std::optional<bool>& preferInt8,
    bool debug = false
);

/** Test-only: Like DetectSttModel but takes a pre-built file list; no filesystem access.
 *  Only used by the host-side C++ test suite (test/cpp/model_detect/model_detect_test.cpp). Not used in
 *  production (Android/iOS use DetectSttModel). Does not validate modelDir existence or
 *  call FileExists on tokens/bpeVocab. */
SttDetectResult DetectSttModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

SttDetectResult DetectSttModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType,
    const std::optional<bool>& preferInt8
);

/**
 * TTS model detection. Pass at least one of `model_dir` or `asset_name`.
 * - `model_dir`: absolute path to extracted model (full file scan when directory exists).
 * - `asset_name`: release asset stem / folder basename (e.g. vits-piper-en_US-lessac-medium); name-only detection when no directory.
 * When both are set, the directory is scanned and derived catalog metadata uses `asset_name` for languages/quantization/sizeTier.
 */
TtsDetectResult DetectTtsModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = "");

/** Test-only: Like DetectTtsModel but takes a pre-built file list; no filesystem access.
 *  Only used by the host-side C++ test suite (test/cpp/model_detect/model_detect_test.cpp). Not used in
 *  production (Android/iOS use DetectTtsModel). Does not validate modelDir existence or
 *  call FileExists / IsDirectory.
 *
 *  Contract for DetectTtsModelFromFiles (shared implementation):
 *  - If `files` is non-empty: full capability scan, ValidateTtsPaths on success, `detectionSources` includes
 *    kFileListing plus kDirName, kFallbackOrder, and/or kExplicitModelType as applicable.
 *  - If `files` is empty: name-only mode (kNameOnly). Infers kinds from the last path component of
 *    `modelDir` only; does not run ValidateTtsPaths; leaves paths empty; sets ok to false with an error
 *    explaining that a full scan is required before createTts. Use for pre-check / UI hints only. */
TtsDetectResult DetectTtsModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/**
 * Enhancement model detection. Pass at least one of `model_dir` or `asset_name`.
 * - `model_dir`: absolute path to extracted model (full file scan when directory exists).
 * - `asset_name`: release asset stem / folder basename; enables name-only detection when no directory.
 * When both are set, directory scan is used and derived catalog metadata uses `asset_name`.
 */
EnhancementDetectResult DetectEnhancementModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/**
 * Source separation model detection. Pass at least one of `model_dir` or `asset_name`.
 * Offline-only (Spleeter directory layout or single UVR ONNX).
 */
SeparationDetectResult DetectSeparationModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/**
 * Speaker embedding model detection. Pass at least one of `model_dir` or `asset_name`.
 * Offline-only (single ONNX; kinds wespeaker / 3d-speaker / nemo).
 */
SpeakerEmbeddingDetectResult DetectSpeakerEmbeddingModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/**
 * Speaker diarization segmentation model detection. Pass at least one of `model_dir` or `asset_name`.
 * Offline-only (model.onnx / model.int8.onnx; kinds pyannote / reverb from pack name).
 */
DiarizationDetectResult DetectDiarizationModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

VadDetectResult DetectVadModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/**
 * Punctuation model detection. Pass at least one of `model_dir` or `asset_name`.
 * Offline (CT) vs online (CNN-BiLSTM) heuristics follow sherpa's Offline/OnlinePunctuationModelConfig.
 * `PunctuationDetectResult::isStreaming` is set per the struct comment (CNN-BiLSTM + ORT preflight).
 */
PunctuationDetectResult DetectPunctuationModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

AlignmentDetectResult DetectAlignmentModel(
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/**
 * Name-only alignment detection for a catalog asset name (no files): the model type
 * the name implies, catalog languages and quantization. `ok` stays false; the result
 * carries a name-only detection source, like the other name-only detectors.
 */
AlignmentDetectResult DetectAlignmentModelFromName(
    const std::string& assetName,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/**
 * OCR pack detection. Pass at least one of `model_dir` or `asset_name`.
 * v1 family: ppocr via Det+Rec+dict co-occurrence (dynamic filename tokens).
 * No ORT online-guard (offline multi-file layout; same rationale as Alignment).
 */
OcrDetectResult DetectOcrModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

LanguageIdDetectResult DetectLanguageIdModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

KwsDetectResult DetectKwsModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

AudioTaggingDetectResult DetectAudioTaggingModel(
    const std::optional<std::string>& model_dir,
    const std::optional<std::string>& asset_name,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectEnhancementModel but takes a pre-built file list; no filesystem access.
 *  Only used by the host-side C++ test suite (test/cpp/model_detect/model_detect_test.cpp). */
EnhancementDetectResult DetectEnhancementModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectSeparationModel but takes a pre-built file list; no filesystem access. */
SeparationDetectResult DetectSeparationModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectSpeakerEmbeddingModel but takes a pre-built file list; no filesystem access. */
SpeakerEmbeddingDetectResult DetectSpeakerEmbeddingModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectDiarizationModel but takes a pre-built file list; no filesystem access. */
DiarizationDetectResult DetectDiarizationModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectVadModel but takes a pre-built file list; no filesystem access.
 *  Only used by the host-side C++ test suite (test/cpp/model_detect/model_detect_test.cpp). */
VadDetectResult DetectVadModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectPunctuationModel but takes a pre-built file list; no filesystem access. */
PunctuationDetectResult DetectPunctuationModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectAlignmentModel but takes a pre-built file list; no filesystem access.
 *  Only used by the host-side C++ test suite (test/cpp/model_detect/model_detect_test.cpp). */
AlignmentDetectResult DetectAlignmentModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectOcrModel but takes a pre-built file list; no filesystem access. */
OcrDetectResult DetectOcrModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Like DetectLanguageIdModel but takes a pre-built file list; no filesystem access. */
LanguageIdDetectResult DetectLanguageIdModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: KWS detection from an already collected recursive file list. */
KwsDetectResult DetectKwsModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

/** Test-only: Audio tagging detection from an already collected recursive file list. */
AudioTaggingDetectResult DetectAudioTaggingModelFromFileList(
    const std::vector<model_detect::FileEntry>& files,
    const std::string& modelDir,
    const std::string& modelType = "auto",
    const std::string& quantization = ""
);

} // namespace sherpaonnx

#endif // SHERPA_ONNX_MODEL_DETECT_H
