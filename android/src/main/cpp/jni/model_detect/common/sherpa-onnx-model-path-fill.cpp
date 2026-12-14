#include "sherpa-onnx-model-path-fill.h"

namespace sherpaonnx {
namespace {

void SetPathFromMap(
    const std::map<std::string, std::string>& m,
    const char* key,
    std::string& out
) {
    const auto it = m.find(key);
    if (it != m.end() && !it->second.empty()) {
        out = it->second;
    }
}

/** The QNN context binaries of a speech recognizer (sherpa-onnx-stt-qnn.h), one place for every bridge. */
void SetQnnPathsFromMap(const std::map<std::string, std::string>& m, SttQnnPaths& out) {
    SetPathFromMap(m, "qnnModel", out.model);
    SetPathFromMap(m, "qnnEncoder", out.encoder);
    SetPathFromMap(m, "qnnPredictor", out.predictor);
    SetPathFromMap(m, "qnnDecoder", out.decoder);
    SetPathFromMap(m, "qnnJoiner", out.joiner);
}

}  // namespace

void FillSttModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SttModelPaths& out
) {
    SetPathFromMap(paths, "encoder", out.encoder);
    SetPathFromMap(paths, "decoder", out.decoder);
    SetPathFromMap(paths, "joiner", out.joiner);
    SetPathFromMap(paths, "tokens", out.tokens);
    SetPathFromMap(paths, "bpeVocab", out.bpeVocab);
    SetPathFromMap(paths, "paraformerModel", out.paraformerModel);
    SetPathFromMap(paths, "ctcModel", out.ctcModel);
    SetPathFromMap(paths, "whisperEncoder", out.whisperEncoder);
    SetPathFromMap(paths, "whisperDecoder", out.whisperDecoder);
    SetPathFromMap(paths, "funasrEncoderAdaptor", out.funasrEncoderAdaptor);
    SetPathFromMap(paths, "funasrLlm", out.funasrLlm);
    SetPathFromMap(paths, "funasrEmbedding", out.funasrEmbedding);
    SetPathFromMap(paths, "funasrTokenizer", out.funasrTokenizer);
    SetPathFromMap(paths, "qwen3ConvFrontend", out.qwen3ConvFrontend);
    SetPathFromMap(paths, "qwen3Encoder", out.qwen3Encoder);
    SetPathFromMap(paths, "qwen3Decoder", out.qwen3Decoder);
    SetPathFromMap(paths, "qwen3Tokenizer", out.qwen3Tokenizer);
    SetPathFromMap(paths, "cohereEncoder", out.cohereEncoder);
    SetPathFromMap(paths, "cohereDecoder", out.cohereDecoder);
    SetPathFromMap(paths, "moonshinePreprocessor", out.moonshinePreprocessor);
    SetPathFromMap(paths, "moonshineEncoder", out.moonshineEncoder);
    SetPathFromMap(paths, "moonshineUncachedDecoder", out.moonshineUncachedDecoder);
    SetPathFromMap(paths, "moonshineCachedDecoder", out.moonshineCachedDecoder);
    SetPathFromMap(paths, "moonshineMergedDecoder", out.moonshineMergedDecoder);
    SetPathFromMap(paths, "fireRedEncoder", out.fireRedEncoder);
    SetPathFromMap(paths, "fireRedDecoder", out.fireRedDecoder);
    SetPathFromMap(paths, "canaryEncoder", out.canaryEncoder);
    SetPathFromMap(paths, "canaryDecoder", out.canaryDecoder);
    SetPathFromMap(paths, "dolphinModel", out.dolphinModel);
    SetPathFromMap(paths, "omnilingualModel", out.omnilingualModel);
    SetPathFromMap(paths, "medasrModel", out.medasrModel);
    SetPathFromMap(paths, "telespeechCtcModel", out.telespeechCtcModel);
    SetQnnPathsFromMap(paths, out.qnn);
}

void FillTtsModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    TtsModelPaths& out
) {
    SetPathFromMap(paths, "ttsModel", out.ttsModel);
    SetPathFromMap(paths, "tokens", out.tokens);
    SetPathFromMap(paths, "lexicon", out.lexicon);
    SetPathFromMap(paths, "voices", out.voices);
    SetPathFromMap(paths, "acousticModel", out.acousticModel);
    SetPathFromMap(paths, "vocoder", out.vocoder);
    SetPathFromMap(paths, "encoder", out.encoder);
    SetPathFromMap(paths, "decoder", out.decoder);
    SetPathFromMap(paths, "lmFlow", out.lmFlow);
    SetPathFromMap(paths, "lmMain", out.lmMain);
    SetPathFromMap(paths, "textConditioner", out.textConditioner);
    SetPathFromMap(paths, "vocabJson", out.vocabJson);
    SetPathFromMap(paths, "tokenScoresJson", out.tokenScoresJson);
    SetPathFromMap(paths, "durationPredictor", out.durationPredictor);
    SetPathFromMap(paths, "textEncoder", out.textEncoder);
    SetPathFromMap(paths, "vectorEstimator", out.vectorEstimator);
    SetPathFromMap(paths, "ttsJson", out.ttsJson);
    SetPathFromMap(paths, "unicodeIndexer", out.unicodeIndexer);
    SetPathFromMap(paths, "voiceStyle", out.voiceStyle);
}

void FillVadModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    VadModelPaths& out
) {
    SetPathFromMap(paths, "model", out.model);
}

void FillEnhancementModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    EnhancementModelPaths& out
) {
    SetPathFromMap(paths, "model", out.model);
    SetPathFromMap(paths, "enrollModel", out.enrollModel);
    SetPathFromMap(paths, "chunkModel", out.chunkModel);
}

void FillSeparationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SeparationModelPaths& out
) {
    SetPathFromMap(paths, "vocals", out.vocals);
    SetPathFromMap(paths, "accompaniment", out.accompaniment);
    SetPathFromMap(paths, "model", out.model);
}

void FillSpeakerEmbeddingModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SpeakerEmbeddingModelPaths& out
) {
    SetPathFromMap(paths, "model", out.model);
}

void FillDiarizationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    DiarizationModelPaths& out
) {
    SetPathFromMap(paths, "model", out.model);
    SetPathFromMap(paths, "metadata", out.metadata);
}

void FillPunctuationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    PunctuationModelPaths& out
) {
    SetPathFromMap(paths, "ct_transformer", out.ct_transformer);
    SetPathFromMap(paths, "cnn_bilstm", out.cnn_bilstm);
    SetPathFromMap(paths, "bpe_vocab", out.bpe_vocab);
}

void FillAlignmentModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    AlignmentModelPaths& out
) {
    SetPathFromMap(paths, "model", out.model);
    SetPathFromMap(paths, "vocab", out.vocab);
}

void FillOcrModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    OcrModelPaths& out
) {
    SetPathFromMap(paths, "det", out.det);
    SetPathFromMap(paths, "rec", out.rec);
    SetPathFromMap(paths, "cls", out.cls);
    SetPathFromMap(paths, "rec_dict", out.rec_dict);
    SetPathFromMap(paths, "manifest", out.manifest);
    SetPathFromMap(paths, "vision_encoder", out.vision_encoder);
    SetPathFromMap(paths, "vision_encoder_data", out.vision_encoder_data);
    SetPathFromMap(paths, "embed_tokens", out.embed_tokens);
    SetPathFromMap(paths, "embed_tokens_data", out.embed_tokens_data);
    SetPathFromMap(paths, "embedding", out.embedding);
    SetPathFromMap(paths, "embedding_data", out.embedding_data);
    SetPathFromMap(paths, "decoder", out.decoder);
    SetPathFromMap(paths, "decoder_data", out.decoder_data);
    SetPathFromMap(paths, "tokenizer", out.tokenizer);
    SetPathFromMap(paths, "patch_embed", out.patch_embed);
    SetPathFromMap(paths, "patch_embed_data", out.patch_embed_data);
    SetPathFromMap(paths, "pos_embed", out.pos_embed);
}

void FillLanguageIdModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    LanguageIdModelPaths& out
) {
    SetPathFromMap(paths, "encoder", out.encoder);
    SetPathFromMap(paths, "decoder", out.decoder);
}

void FillKwsModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    KwsModelPaths& out
) {
    SetPathFromMap(paths, "encoder", out.encoder);
    SetPathFromMap(paths, "decoder", out.decoder);
    SetPathFromMap(paths, "joiner", out.joiner);
    SetPathFromMap(paths, "tokens", out.tokens);
    SetPathFromMap(paths, "keywords", out.keywords);
}

void FillAudioTaggingModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    AudioTaggingModelPaths& out
) {
    SetPathFromMap(paths, "model", out.model);
    SetPathFromMap(paths, "labels", out.labels);
}

void FillOnlineSttModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    OnlineSttModelPaths& out
) {
    SetPathFromMap(paths, "encoder", out.encoder);
    SetPathFromMap(paths, "decoder", out.decoder);
    SetPathFromMap(paths, "joiner", out.joiner);
    SetPathFromMap(paths, "tokens", out.tokens);
    SetPathFromMap(paths, "model", out.model);
    SetPathFromMap(paths, "bpeVocab", out.bpeVocab);
    SetQnnPathsFromMap(paths, out.qnn);
}

void PutPathIfNonEmpty(
    std::map<std::string, std::string>& out,
    const char* key,
    const std::string& path
) {
    if (!path.empty()) {
        out.emplace(key, path);
    }
}

std::map<std::string, std::string> SttModelPathsToStringMap(const SttModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "encoder", paths.encoder);
    PutPathIfNonEmpty(out, "decoder", paths.decoder);
    PutPathIfNonEmpty(out, "joiner", paths.joiner);
    PutPathIfNonEmpty(out, "tokens", paths.tokens);
    PutPathIfNonEmpty(out, "bpeVocab", paths.bpeVocab);
    PutPathIfNonEmpty(out, "paraformerModel", paths.paraformerModel);
    PutPathIfNonEmpty(out, "ctcModel", paths.ctcModel);
    PutPathIfNonEmpty(out, "whisperEncoder", paths.whisperEncoder);
    PutPathIfNonEmpty(out, "whisperDecoder", paths.whisperDecoder);
    PutPathIfNonEmpty(out, "funasrEncoderAdaptor", paths.funasrEncoderAdaptor);
    PutPathIfNonEmpty(out, "funasrLlm", paths.funasrLlm);
    PutPathIfNonEmpty(out, "funasrEmbedding", paths.funasrEmbedding);
    PutPathIfNonEmpty(out, "funasrTokenizer", paths.funasrTokenizer);
    PutPathIfNonEmpty(out, "qwen3ConvFrontend", paths.qwen3ConvFrontend);
    PutPathIfNonEmpty(out, "qwen3Encoder", paths.qwen3Encoder);
    PutPathIfNonEmpty(out, "qwen3Decoder", paths.qwen3Decoder);
    PutPathIfNonEmpty(out, "qwen3Tokenizer", paths.qwen3Tokenizer);
    PutPathIfNonEmpty(out, "cohereEncoder", paths.cohereEncoder);
    PutPathIfNonEmpty(out, "cohereDecoder", paths.cohereDecoder);
    PutPathIfNonEmpty(out, "moonshinePreprocessor", paths.moonshinePreprocessor);
    PutPathIfNonEmpty(out, "moonshineEncoder", paths.moonshineEncoder);
    PutPathIfNonEmpty(out, "moonshineUncachedDecoder", paths.moonshineUncachedDecoder);
    PutPathIfNonEmpty(out, "moonshineCachedDecoder", paths.moonshineCachedDecoder);
    PutPathIfNonEmpty(out, "moonshineMergedDecoder", paths.moonshineMergedDecoder);
    PutPathIfNonEmpty(out, "fireRedEncoder", paths.fireRedEncoder);
    PutPathIfNonEmpty(out, "fireRedDecoder", paths.fireRedDecoder);
    PutPathIfNonEmpty(out, "canaryEncoder", paths.canaryEncoder);
    PutPathIfNonEmpty(out, "canaryDecoder", paths.canaryDecoder);
    PutPathIfNonEmpty(out, "dolphinModel", paths.dolphinModel);
    PutPathIfNonEmpty(out, "omnilingualModel", paths.omnilingualModel);
    PutPathIfNonEmpty(out, "medasrModel", paths.medasrModel);
    PutPathIfNonEmpty(out, "telespeechCtcModel", paths.telespeechCtcModel);
    PutPathIfNonEmpty(out, "qnnModel", paths.qnn.model);
    PutPathIfNonEmpty(out, "qnnEncoder", paths.qnn.encoder);
    PutPathIfNonEmpty(out, "qnnPredictor", paths.qnn.predictor);
    PutPathIfNonEmpty(out, "qnnDecoder", paths.qnn.decoder);
    PutPathIfNonEmpty(out, "qnnJoiner", paths.qnn.joiner);
    return out;
}

std::map<std::string, std::string> TtsModelPathsToStringMap(const TtsModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "ttsModel", paths.ttsModel);
    PutPathIfNonEmpty(out, "tokens", paths.tokens);
    PutPathIfNonEmpty(out, "lexicon", paths.lexicon);
    PutPathIfNonEmpty(out, "voices", paths.voices);
    PutPathIfNonEmpty(out, "acousticModel", paths.acousticModel);
    PutPathIfNonEmpty(out, "vocoder", paths.vocoder);
    PutPathIfNonEmpty(out, "encoder", paths.encoder);
    PutPathIfNonEmpty(out, "decoder", paths.decoder);
    PutPathIfNonEmpty(out, "lmFlow", paths.lmFlow);
    PutPathIfNonEmpty(out, "lmMain", paths.lmMain);
    PutPathIfNonEmpty(out, "textConditioner", paths.textConditioner);
    PutPathIfNonEmpty(out, "vocabJson", paths.vocabJson);
    PutPathIfNonEmpty(out, "tokenScoresJson", paths.tokenScoresJson);
    PutPathIfNonEmpty(out, "durationPredictor", paths.durationPredictor);
    PutPathIfNonEmpty(out, "textEncoder", paths.textEncoder);
    PutPathIfNonEmpty(out, "vectorEstimator", paths.vectorEstimator);
    PutPathIfNonEmpty(out, "ttsJson", paths.ttsJson);
    PutPathIfNonEmpty(out, "unicodeIndexer", paths.unicodeIndexer);
    PutPathIfNonEmpty(out, "voiceStyle", paths.voiceStyle);
    return out;
}

std::map<std::string, std::string> VadModelPathsToStringMap(const VadModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "model", paths.model);
    return out;
}

std::map<std::string, std::string> EnhancementModelPathsToStringMap(
    const EnhancementModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "model", paths.model);
    PutPathIfNonEmpty(out, "enrollModel", paths.enrollModel);
    PutPathIfNonEmpty(out, "chunkModel", paths.chunkModel);
    return out;
}

std::map<std::string, std::string> SeparationModelPathsToStringMap(
    const SeparationModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "vocals", paths.vocals);
    PutPathIfNonEmpty(out, "accompaniment", paths.accompaniment);
    PutPathIfNonEmpty(out, "model", paths.model);
    return out;
}

std::map<std::string, std::string> SpeakerEmbeddingModelPathsToStringMap(
    const SpeakerEmbeddingModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "model", paths.model);
    return out;
}

std::map<std::string, std::string> DiarizationModelPathsToStringMap(
    const DiarizationModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "model", paths.model);
    PutPathIfNonEmpty(out, "metadata", paths.metadata);
    return out;
}

std::map<std::string, std::string> PunctuationModelPathsToStringMap(
    const PunctuationModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "ct_transformer", paths.ct_transformer);
    PutPathIfNonEmpty(out, "cnn_bilstm", paths.cnn_bilstm);
    PutPathIfNonEmpty(out, "bpe_vocab", paths.bpe_vocab);
    return out;
}

std::map<std::string, std::string> AlignmentModelPathsToStringMap(
    const AlignmentModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "model", paths.model);
    PutPathIfNonEmpty(out, "vocab", paths.vocab);
    return out;
}

std::map<std::string, std::string> OcrModelPathsToStringMap(
    const OcrModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "det", paths.det);
    PutPathIfNonEmpty(out, "rec", paths.rec);
    PutPathIfNonEmpty(out, "cls", paths.cls);
    PutPathIfNonEmpty(out, "rec_dict", paths.rec_dict);
    PutPathIfNonEmpty(out, "manifest", paths.manifest);
    PutPathIfNonEmpty(out, "vision_encoder", paths.vision_encoder);
    PutPathIfNonEmpty(out, "vision_encoder_data", paths.vision_encoder_data);
    PutPathIfNonEmpty(out, "embed_tokens", paths.embed_tokens);
    PutPathIfNonEmpty(out, "embed_tokens_data", paths.embed_tokens_data);
    PutPathIfNonEmpty(out, "embedding", paths.embedding);
    PutPathIfNonEmpty(out, "embedding_data", paths.embedding_data);
    PutPathIfNonEmpty(out, "decoder", paths.decoder);
    PutPathIfNonEmpty(out, "decoder_data", paths.decoder_data);
    PutPathIfNonEmpty(out, "tokenizer", paths.tokenizer);
    PutPathIfNonEmpty(out, "patch_embed", paths.patch_embed);
    PutPathIfNonEmpty(out, "patch_embed_data", paths.patch_embed_data);
    PutPathIfNonEmpty(out, "pos_embed", paths.pos_embed);
    return out;
}

std::map<std::string, std::string> LanguageIdModelPathsToStringMap(
    const LanguageIdModelPaths& paths) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "encoder", paths.encoder);
    PutPathIfNonEmpty(out, "decoder", paths.decoder);
    return out;
}

std::map<std::string, std::string> KwsModelPathsToStringMap(
    const KwsModelPaths& paths
) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "encoder", paths.encoder);
    PutPathIfNonEmpty(out, "decoder", paths.decoder);
    PutPathIfNonEmpty(out, "joiner", paths.joiner);
    PutPathIfNonEmpty(out, "tokens", paths.tokens);
    PutPathIfNonEmpty(out, "keywords", paths.keywords);
    return out;
}

std::map<std::string, std::string> AudioTaggingModelPathsToStringMap(
    const AudioTaggingModelPaths& paths
) {
    std::map<std::string, std::string> out;
    PutPathIfNonEmpty(out, "model", paths.model);
    PutPathIfNonEmpty(out, "labels", paths.labels);
    return out;
}

}  // namespace sherpaonnx
