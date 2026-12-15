#include "sherpa-onnx-model-path-fill.h"

namespace sherpaonnx {

// The one native list of the path keys of each model-paths type: its key in the string map (the key
// the Kotlin and Swift layers read and the custom init reads back) and where the path lives in the
// struct. The TypeScript side keeps its own list per detect category in src/detect/detectPathKeys.ts
// (key for key, same order; detectPathKeysGuard.test.ts compares them). Fill and ToStringMap are both driven by it, so a key exists in both directions or in
// neither. The static_assert fails the build when a path is added to a struct without a row here
// (these structs hold nothing but strings).
#define PATH_FIELD(P, key, expr) \
    PathField<P> { key, [](P& p) -> std::string& { return p.expr; }, \
                   [](const P& p) -> const std::string& { return p.expr; } }

#define PATH_TABLE(P, ...)                                                                   \
    template <>                                                                              \
    const PathTable<P>& ModelPathFields<P>() {                                               \
        static const PathField<P> fields[] = {__VA_ARGS__};                                  \
        static_assert(sizeof(P) == sizeof(fields) / sizeof(fields[0]) * sizeof(std::string), \
                      #P ": a path of the struct has no row in its table");                  \
        static const PathTable<P> table{fields, sizeof(fields) / sizeof(fields[0])};         \
        return table;                                                                        \
    }

PATH_TABLE(SttModelPaths,
    PATH_FIELD(SttModelPaths, "encoder", encoder),
    PATH_FIELD(SttModelPaths, "decoder", decoder),
    PATH_FIELD(SttModelPaths, "joiner", joiner),
    PATH_FIELD(SttModelPaths, "tokens", tokens),
    PATH_FIELD(SttModelPaths, "bpeVocab", bpeVocab),
    PATH_FIELD(SttModelPaths, "paraformerModel", paraformerModel),
    PATH_FIELD(SttModelPaths, "ctcModel", ctcModel),
    PATH_FIELD(SttModelPaths, "whisperEncoder", whisperEncoder),
    PATH_FIELD(SttModelPaths, "whisperDecoder", whisperDecoder),
    PATH_FIELD(SttModelPaths, "funasrEncoderAdaptor", funasrEncoderAdaptor),
    PATH_FIELD(SttModelPaths, "funasrLlm", funasrLlm),
    PATH_FIELD(SttModelPaths, "funasrEmbedding", funasrEmbedding),
    PATH_FIELD(SttModelPaths, "funasrTokenizer", funasrTokenizer),
    PATH_FIELD(SttModelPaths, "qwen3ConvFrontend", qwen3ConvFrontend),
    PATH_FIELD(SttModelPaths, "qwen3Encoder", qwen3Encoder),
    PATH_FIELD(SttModelPaths, "qwen3Decoder", qwen3Decoder),
    PATH_FIELD(SttModelPaths, "qwen3Tokenizer", qwen3Tokenizer),
    PATH_FIELD(SttModelPaths, "cohereEncoder", cohereEncoder),
    PATH_FIELD(SttModelPaths, "cohereDecoder", cohereDecoder),
    PATH_FIELD(SttModelPaths, "moonshinePreprocessor", moonshinePreprocessor),
    PATH_FIELD(SttModelPaths, "moonshineEncoder", moonshineEncoder),
    PATH_FIELD(SttModelPaths, "moonshineUncachedDecoder", moonshineUncachedDecoder),
    PATH_FIELD(SttModelPaths, "moonshineCachedDecoder", moonshineCachedDecoder),
    PATH_FIELD(SttModelPaths, "moonshineMergedDecoder", moonshineMergedDecoder),
    PATH_FIELD(SttModelPaths, "fireRedEncoder", fireRedEncoder),
    PATH_FIELD(SttModelPaths, "fireRedDecoder", fireRedDecoder),
    PATH_FIELD(SttModelPaths, "canaryEncoder", canaryEncoder),
    PATH_FIELD(SttModelPaths, "canaryDecoder", canaryDecoder),
    PATH_FIELD(SttModelPaths, "dolphinModel", dolphinModel),
    PATH_FIELD(SttModelPaths, "omnilingualModel", omnilingualModel),
    PATH_FIELD(SttModelPaths, "medasrModel", medasrModel),
    PATH_FIELD(SttModelPaths, "telespeechCtcModel", telespeechCtcModel),
    PATH_FIELD(SttModelPaths, "qnnModel", qnn.model),
    PATH_FIELD(SttModelPaths, "qnnEncoder", qnn.encoder),
    PATH_FIELD(SttModelPaths, "qnnPredictor", qnn.predictor),
    PATH_FIELD(SttModelPaths, "qnnDecoder", qnn.decoder),
    PATH_FIELD(SttModelPaths, "qnnJoiner", qnn.joiner))

PATH_TABLE(TtsModelPaths,
    PATH_FIELD(TtsModelPaths, "ttsModel", ttsModel),
    PATH_FIELD(TtsModelPaths, "tokens", tokens),
    PATH_FIELD(TtsModelPaths, "lexicon", lexicon),
    PATH_FIELD(TtsModelPaths, "voices", voices),
    PATH_FIELD(TtsModelPaths, "acousticModel", acousticModel),
    PATH_FIELD(TtsModelPaths, "vocoder", vocoder),
    PATH_FIELD(TtsModelPaths, "encoder", encoder),
    PATH_FIELD(TtsModelPaths, "decoder", decoder),
    PATH_FIELD(TtsModelPaths, "lmFlow", lmFlow),
    PATH_FIELD(TtsModelPaths, "lmMain", lmMain),
    PATH_FIELD(TtsModelPaths, "textConditioner", textConditioner),
    PATH_FIELD(TtsModelPaths, "vocabJson", vocabJson),
    PATH_FIELD(TtsModelPaths, "tokenScoresJson", tokenScoresJson),
    PATH_FIELD(TtsModelPaths, "durationPredictor", durationPredictor),
    PATH_FIELD(TtsModelPaths, "textEncoder", textEncoder),
    PATH_FIELD(TtsModelPaths, "vectorEstimator", vectorEstimator),
    PATH_FIELD(TtsModelPaths, "ttsJson", ttsJson),
    PATH_FIELD(TtsModelPaths, "unicodeIndexer", unicodeIndexer),
    PATH_FIELD(TtsModelPaths, "voiceStyle", voiceStyle))

PATH_TABLE(VadModelPaths,
    PATH_FIELD(VadModelPaths, "model", model))

PATH_TABLE(EnhancementModelPaths,
    PATH_FIELD(EnhancementModelPaths, "model", model),
    PATH_FIELD(EnhancementModelPaths, "enrollModel", enrollModel),
    PATH_FIELD(EnhancementModelPaths, "chunkModel", chunkModel))

PATH_TABLE(SeparationModelPaths,
    PATH_FIELD(SeparationModelPaths, "vocals", vocals),
    PATH_FIELD(SeparationModelPaths, "accompaniment", accompaniment),
    PATH_FIELD(SeparationModelPaths, "model", model))

PATH_TABLE(SpeakerEmbeddingModelPaths,
    PATH_FIELD(SpeakerEmbeddingModelPaths, "model", model))

PATH_TABLE(DiarizationModelPaths,
    PATH_FIELD(DiarizationModelPaths, "model", model),
    PATH_FIELD(DiarizationModelPaths, "metadata", metadata))

PATH_TABLE(PunctuationModelPaths,
    PATH_FIELD(PunctuationModelPaths, "ct_transformer", ct_transformer),
    PATH_FIELD(PunctuationModelPaths, "cnn_bilstm", cnn_bilstm),
    PATH_FIELD(PunctuationModelPaths, "bpe_vocab", bpe_vocab))

PATH_TABLE(AlignmentModelPaths,
    PATH_FIELD(AlignmentModelPaths, "model", model),
    PATH_FIELD(AlignmentModelPaths, "vocab", vocab))

PATH_TABLE(OcrModelPaths,
    PATH_FIELD(OcrModelPaths, "det", det),
    PATH_FIELD(OcrModelPaths, "rec", rec),
    PATH_FIELD(OcrModelPaths, "cls", cls),
    PATH_FIELD(OcrModelPaths, "rec_dict", rec_dict),
    PATH_FIELD(OcrModelPaths, "manifest", manifest),
    PATH_FIELD(OcrModelPaths, "vision_encoder", vision_encoder),
    PATH_FIELD(OcrModelPaths, "vision_encoder_data", vision_encoder_data),
    PATH_FIELD(OcrModelPaths, "embed_tokens", embed_tokens),
    PATH_FIELD(OcrModelPaths, "embed_tokens_data", embed_tokens_data),
    PATH_FIELD(OcrModelPaths, "embedding", embedding),
    PATH_FIELD(OcrModelPaths, "embedding_data", embedding_data),
    PATH_FIELD(OcrModelPaths, "decoder", decoder),
    PATH_FIELD(OcrModelPaths, "decoder_data", decoder_data),
    PATH_FIELD(OcrModelPaths, "tokenizer", tokenizer),
    PATH_FIELD(OcrModelPaths, "patch_embed", patch_embed),
    PATH_FIELD(OcrModelPaths, "patch_embed_data", patch_embed_data),
    PATH_FIELD(OcrModelPaths, "pos_embed", pos_embed))

PATH_TABLE(LanguageIdModelPaths,
    PATH_FIELD(LanguageIdModelPaths, "encoder", encoder),
    PATH_FIELD(LanguageIdModelPaths, "decoder", decoder))

PATH_TABLE(KwsModelPaths,
    PATH_FIELD(KwsModelPaths, "encoder", encoder),
    PATH_FIELD(KwsModelPaths, "decoder", decoder),
    PATH_FIELD(KwsModelPaths, "joiner", joiner),
    PATH_FIELD(KwsModelPaths, "tokens", tokens),
    PATH_FIELD(KwsModelPaths, "keywords", keywords))

PATH_TABLE(AudioTaggingModelPaths,
    PATH_FIELD(AudioTaggingModelPaths, "model", model),
    PATH_FIELD(AudioTaggingModelPaths, "labels", labels))

PATH_TABLE(OnlineSttModelPaths,
    PATH_FIELD(OnlineSttModelPaths, "encoder", encoder),
    PATH_FIELD(OnlineSttModelPaths, "decoder", decoder),
    PATH_FIELD(OnlineSttModelPaths, "joiner", joiner),
    PATH_FIELD(OnlineSttModelPaths, "tokens", tokens),
    PATH_FIELD(OnlineSttModelPaths, "model", model),
    PATH_FIELD(OnlineSttModelPaths, "bpeVocab", bpeVocab),
    PATH_FIELD(OnlineSttModelPaths, "qnnModel", qnn.model),
    PATH_FIELD(OnlineSttModelPaths, "qnnEncoder", qnn.encoder),
    PATH_FIELD(OnlineSttModelPaths, "qnnPredictor", qnn.predictor),
    PATH_FIELD(OnlineSttModelPaths, "qnnDecoder", qnn.decoder),
    PATH_FIELD(OnlineSttModelPaths, "qnnJoiner", qnn.joiner))

#undef PATH_TABLE
#undef PATH_FIELD

void FillSttModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SttModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillTtsModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    TtsModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillVadModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    VadModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillEnhancementModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    EnhancementModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillSeparationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SeparationModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillSpeakerEmbeddingModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SpeakerEmbeddingModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillDiarizationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    DiarizationModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillPunctuationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    PunctuationModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillAlignmentModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    AlignmentModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillOcrModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    OcrModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillLanguageIdModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    LanguageIdModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillKwsModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    KwsModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillAudioTaggingModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    AudioTaggingModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

void FillOnlineSttModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    OnlineSttModelPaths& out
) {
    FillModelPathsFromStringMap(paths, out);
}

std::map<std::string, std::string> SttModelPathsToStringMap(const SttModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> TtsModelPathsToStringMap(const TtsModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> VadModelPathsToStringMap(const VadModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> EnhancementModelPathsToStringMap(const EnhancementModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> SeparationModelPathsToStringMap(const SeparationModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> SpeakerEmbeddingModelPathsToStringMap(const SpeakerEmbeddingModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> DiarizationModelPathsToStringMap(const DiarizationModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> PunctuationModelPathsToStringMap(const PunctuationModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> AlignmentModelPathsToStringMap(const AlignmentModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> OcrModelPathsToStringMap(const OcrModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::string OcrModelDirFromPaths(const OcrModelPaths& paths) {
    const auto parentOf = [](const std::string& path) {
        const size_t slash = path.find_last_of('/');
        return slash == std::string::npos ? std::string() : path.substr(0, slash);
    };
    const std::map<std::string, std::string> map = OcrModelPathsToStringMap(paths);
    for (const char* anchor : {"det", "vision_encoder", "manifest", "rec", "tokenizer"}) {
        const auto it = map.find(anchor);
        if (it == map.end()) continue;
        const std::string dir = parentOf(it->second);
        if (!dir.empty()) return dir;
    }
    return map.empty() ? std::string() : parentOf(map.begin()->second);
}

std::map<std::string, std::string> LanguageIdModelPathsToStringMap(const LanguageIdModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> KwsModelPathsToStringMap(const KwsModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

std::map<std::string, std::string> AudioTaggingModelPathsToStringMap(const AudioTaggingModelPaths& paths) {
    return ModelPathsToStringMap(paths);
}

}  // namespace sherpaonnx
