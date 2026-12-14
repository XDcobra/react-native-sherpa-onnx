/**
 * Catalog test: GetCustomModelPathRequirements must match the static tables in
 * sherpa-onnx-validate-*.cpp (source of truth for custom-init UI required/optional).
 */
#include "sherpa-onnx-validate-custom.h"

#include <algorithm>
#include <gtest/gtest.h>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

namespace {

struct FieldExpectation {
    const char* key;
    bool required;
    std::optional<bool> isDirectory;
};

using FieldList = std::vector<FieldExpectation>;

void ExpectRequirementsMatch(
    const char* category,
    const char* modelType,
    const FieldList& expected
) {
    const auto reqs = sherpaonnx::GetCustomModelPathRequirements(category, modelType);
    ASSERT_EQ(reqs.fields.size(), expected.size())
        << category << "/" << modelType << " field count mismatch";
    for (const auto& exp : expected) {
        const auto it = std::find_if(
            reqs.fields.begin(),
            reqs.fields.end(),
            [&](const sherpaonnx::CustomPathFieldSpec& field) {
                return field.key == exp.key;
            });
        ASSERT_NE(it, reqs.fields.end())
            << category << "/" << modelType << " missing field " << exp.key;
        EXPECT_EQ(it->required, exp.required)
            << category << "/" << modelType << " required flag for " << exp.key;
        if (exp.isDirectory.has_value()) {
            EXPECT_EQ(it->isDirectory, *exp.isDirectory)
                << category << "/" << modelType << " isDirectory for " << exp.key;
        } else {
            EXPECT_FALSE(it->isDirectory)
                << category << "/" << modelType << " isDirectory for " << exp.key;
        }
    }
}

const FieldList kSttTransducerFields = {
    {"encoder", true, std::nullopt},
    {"decoder", true, std::nullopt},
    {"joiner", true, std::nullopt},
    {"tokens", true, std::nullopt},
    {"bpeVocab", false, std::nullopt},
};

const FieldList kSttCtcFields = {
    {"ctcModel", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kSttParaformerOfflineFields = {
    {"paraformerModel", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kSttWhisperFields = {
    {"whisperEncoder", true, std::nullopt},
    {"whisperDecoder", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kSttFunAsrNanoFields = {
    {"funasrEncoderAdaptor", true, std::nullopt},
    {"funasrLlm", true, std::nullopt},
    {"funasrEmbedding", true, std::nullopt},
    {"funasrTokenizer", true, std::nullopt},
};

const FieldList kSttQwen3AsrFields = {
    {"qwen3ConvFrontend", true, std::nullopt},
    {"qwen3Encoder", true, std::nullopt},
    {"qwen3Decoder", true, std::nullopt},
    {"qwen3Tokenizer", true, std::nullopt},
};

const FieldList kSttCohereFields = {
    {"cohereEncoder", true, std::nullopt},
    {"cohereDecoder", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kSttMoonshineV1Fields = {
    {"moonshinePreprocessor", true, std::nullopt},
    {"moonshineEncoder", true, std::nullopt},
    {"moonshineUncachedDecoder", true, std::nullopt},
    {"moonshineCachedDecoder", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kSttMoonshineV2Fields = {
    {"moonshineEncoder", true, std::nullopt},
    {"moonshineMergedDecoder", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kSttEncoderDecoderTokensFields = {
    {"fireRedEncoder", true, std::nullopt},
    {"fireRedDecoder", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kSttSingleModelTokensFields = {
    {"dolphinModel", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kStreamingTransducerFields = {
    {"encoder", true, std::nullopt},
    {"decoder", true, std::nullopt},
    {"joiner", true, std::nullopt},
    {"tokens", true, std::nullopt},
    {"bpeVocab", false, std::nullopt},
};

const FieldList kStreamingParaformerFields = {
    {"encoder", true, std::nullopt},
    {"decoder", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kStreamingSingleModelFields = {
    {"model", true, std::nullopt},
    {"tokens", true, std::nullopt},
};

const FieldList kTtsVitsFields = {
    {"ttsModel", true, false},
    {"tokens", true, false},
    {"lexicon", false, false},
};

const FieldList kTtsMatchaFields = {
    {"acousticModel", true, false},
    {"vocoder", true, false},
    {"tokens", true, false},
    {"lexicon", false, false},
};

const FieldList kTtsKokoroFields = {
    {"ttsModel", true, false},
    {"tokens", true, false},
    {"voices", true, false},
    {"lexicon", false, false},
};

const FieldList kTtsPocketFields = {
    {"lmFlow", true, false},
    {"lmMain", true, false},
    {"encoder", true, false},
    {"decoder", true, false},
    {"textConditioner", true, false},
    {"vocabJson", true, false},
    {"tokenScoresJson", true, false},
};

const FieldList kTtsZipvoiceFields = {
    {"encoder", true, false},
    {"decoder", true, false},
    {"vocoder", true, false},
    {"tokens", true, false},
    {"lexicon", false, false},
};

const FieldList kTtsSupertonicFields = {
    {"durationPredictor", true, false},
    {"textEncoder", true, false},
    {"vectorEstimator", true, false},
    {"vocoder", true, false},
    {"ttsJson", true, false},
    {"unicodeIndexer", true, false},
    {"voiceStyle", true, false},
};

/** The fields plus the optional QNN alternative keys (sherpa-onnx-stt-qnn.h). */
FieldList WithQnn(FieldList fields, std::initializer_list<const char*> qnnKeys) {
    for (const char* k : qnnKeys) fields.push_back({k, false, std::nullopt});
    return fields;
}

}  // namespace

TEST(CustomPathRequirementsCatalog, OfflineSttTransducerFamily) {
    const FieldList withQnn = WithQnn(kSttTransducerFields, {"qnnEncoder", "qnnDecoder", "qnnJoiner"});
    ExpectRequirementsMatch("stt", "transducer", withQnn);
    ExpectRequirementsMatch("stt", "nemo_transducer", withQnn);
}

TEST(CustomPathRequirementsCatalog, OfflineSttCtcFamily) {
    for (const char* modelType : {"nemo_ctc", "sense_voice", "zipformer_ctc", "ctc"}) {
        ExpectRequirementsMatch("stt", modelType, WithQnn(kSttCtcFields, {"qnnModel"}));
    }
    for (const char* modelType : {"wenet_ctc", "tone_ctc"}) {
        ExpectRequirementsMatch("stt", modelType, kSttCtcFields);
    }
}

TEST(CustomPathRequirementsCatalog, OfflineSttDistinctLayouts) {
    ExpectRequirementsMatch("stt", "paraformer",
                            WithQnn(kSttParaformerOfflineFields, {"qnnEncoder", "qnnPredictor", "qnnDecoder"}));
    ExpectRequirementsMatch("stt", "whisper", WithQnn(kSttWhisperFields, {"qnnEncoder", "qnnDecoder"}));
    ExpectRequirementsMatch("stt", "funasr_nano", kSttFunAsrNanoFields);
    ExpectRequirementsMatch("stt", "qwen3_asr", kSttQwen3AsrFields);
    ExpectRequirementsMatch("stt", "cohere_transcribe", kSttCohereFields);
    ExpectRequirementsMatch("stt", "moonshine", WithQnn(kSttMoonshineV1Fields, {"qnnEncoder", "qnnDecoder"}));
    ExpectRequirementsMatch("stt", "moonshine_v2", kSttMoonshineV2Fields);
    ExpectRequirementsMatch("stt", "fire_red_asr", kSttEncoderDecoderTokensFields);
    ExpectRequirementsMatch("stt", "canary", {
        {"canaryEncoder", true, std::nullopt},
        {"canaryDecoder", true, std::nullopt},
        {"tokens", true, std::nullopt},
    });
    ExpectRequirementsMatch("stt", "dolphin", kSttSingleModelTokensFields);
    ExpectRequirementsMatch("stt", "omnilingual", {
        {"omnilingualModel", true, std::nullopt},
        {"tokens", true, std::nullopt},
    });
    ExpectRequirementsMatch("stt", "medasr", {
        {"medasrModel", true, std::nullopt},
        {"tokens", true, std::nullopt},
    });
    ExpectRequirementsMatch("stt", "telespeech_ctc", {
        {"telespeechCtcModel", true, std::nullopt},
        {"tokens", true, std::nullopt},
    });
}

TEST(CustomPathRequirementsCatalog, StreamingSttLayouts) {
    const FieldList transducerWithQnn =
        WithQnn(kStreamingTransducerFields, {"qnnEncoder", "qnnDecoder", "qnnJoiner"});
    ExpectRequirementsMatch("stt_streaming", "transducer", transducerWithQnn);
    ExpectRequirementsMatch("stt_streaming", "nemo_transducer", transducerWithQnn);
    ExpectRequirementsMatch("stt_streaming", "paraformer", kStreamingParaformerFields);
    for (const char* modelType : {"zipformer2_ctc", "nemo_ctc", "tone_ctc"}) {
        ExpectRequirementsMatch("stt_streaming", modelType, kStreamingSingleModelFields);
    }
}

TEST(CustomPathRequirementsCatalog, TtsLayouts) {
    ExpectRequirementsMatch("tts", "vits", kTtsVitsFields);
    ExpectRequirementsMatch("tts", "matcha", kTtsMatchaFields);
    ExpectRequirementsMatch("tts", "kokoro", kTtsKokoroFields);
    ExpectRequirementsMatch("tts", "kitten", kTtsKokoroFields);
    ExpectRequirementsMatch("tts", "pocket", kTtsPocketFields);
    ExpectRequirementsMatch("tts", "zipvoice", kTtsZipvoiceFields);
    ExpectRequirementsMatch("tts", "supertonic", kTtsSupertonicFields);
}

TEST(CustomPathRequirementsCatalog, VadEnhancementAlignmentPunctuation) {
    ExpectRequirementsMatch("vad", "silero_vad", {{"model", true, std::nullopt}});
    ExpectRequirementsMatch("vad", "ten_vad", {{"model", true, std::nullopt}});
    ExpectRequirementsMatch("enhancement", "gtcrn", {{"model", true, std::nullopt}});
    ExpectRequirementsMatch("enhancement", "dpdfnet", {{"model", true, std::nullopt}});
    ExpectRequirementsMatch("enhancement", "voxlock", {
        {"enrollModel", true, std::nullopt},
        {"chunkModel", true, std::nullopt},
    });
    ExpectRequirementsMatch("diarization", "pyannote", {{"model", true, std::nullopt}});
    ExpectRequirementsMatch("diarization", "reverb", {{"model", true, std::nullopt}});
    ExpectRequirementsMatch("diarization", "sortformer", {
        {"model", true, std::nullopt},
        {"metadata", false, std::nullopt},
    });
    ExpectRequirementsMatch("separation", "spleeter", {
        {"vocals", true, std::nullopt},
        {"accompaniment", true, std::nullopt},
    });
    ExpectRequirementsMatch("separation", "uvr", {{"model", true, std::nullopt}});
    ExpectRequirementsMatch("alignment", "wav2vec2", {
        {"model", true, std::nullopt},
        {"vocab", false, std::nullopt},
    });
    ExpectRequirementsMatch("ocr", "ppocr", {
        {"det", true, std::nullopt},
        {"rec", true, std::nullopt},
        {"rec_dict", true, std::nullopt},
        {"cls", false, std::nullopt},
    });
    ExpectRequirementsMatch("ocr", "doctr", {
        {"det", true, std::nullopt},
        {"rec", true, std::nullopt},
        {"manifest", true, std::nullopt},
        {"cls", false, std::nullopt},
        {"rec_dict", false, std::nullopt},
    });
    const FieldList kOcrDocVlmFields = {
        {"vision_encoder", true, std::nullopt},
        {"vision_encoder_data", true, std::nullopt},
        {"embed_tokens", true, std::nullopt},
        {"embed_tokens_data", true, std::nullopt},
        {"decoder", true, std::nullopt},
        {"decoder_data", true, std::nullopt},
        {"tokenizer", true, std::nullopt},
        {"manifest", true, std::nullopt},
    };
    ExpectRequirementsMatch("ocr", "doc_vlm", kOcrDocVlmFields);
    FieldList kOcrNemotronParseFields = kOcrDocVlmFields;
    kOcrNemotronParseFields.insert(
        kOcrNemotronParseFields.end(),
        {
            {"patch_embed", true, std::nullopt},
            {"patch_embed_data", false, std::nullopt},
            {"pos_embed", true, std::nullopt},
        });
    ExpectRequirementsMatch("ocr", "nemotron_parse", kOcrNemotronParseFields);
    ExpectRequirementsMatch("ocr", "nemotron-parse", kOcrNemotronParseFields);
    const FieldList kOcrPaddleocrVlFields = {
        {"vision_encoder", true, std::nullopt},
        {"vision_encoder_data", false, std::nullopt},
        {"embedding", true, std::nullopt},
        {"embedding_data", false, std::nullopt},
        {"decoder", true, std::nullopt},
        {"decoder_data", false, std::nullopt},
        {"tokenizer", true, std::nullopt},
        {"manifest", false, std::nullopt},
    };
    ExpectRequirementsMatch("ocr", "paddleocr_vl", kOcrPaddleocrVlFields);
    ExpectRequirementsMatch("ocr", "paddleocr-vl", kOcrPaddleocrVlFields);
    ExpectRequirementsMatch("punctuation", "ct_transformer", {{"ct_transformer", true, std::nullopt}});
    ExpectRequirementsMatch("punctuation", "cnn_bilstm", {
        {"cnn_bilstm", true, std::nullopt},
        {"bpe_vocab", true, std::nullopt},
    });
    ExpectRequirementsMatch("languageid", "whisper", {
        {"encoder", true, std::nullopt},
        {"decoder", true, std::nullopt},
    });
    ExpectRequirementsMatch("kws", "transducer", {
        {"encoder", true, std::nullopt},
        {"decoder", true, std::nullopt},
        {"joiner", true, std::nullopt},
        {"tokens", true, std::nullopt},
        {"keywords", true, std::nullopt},
    });
    ExpectRequirementsMatch("audiotagging", "ced", {
        {"model", true, std::nullopt},
        {"labels", true, std::nullopt},
    });
    ExpectRequirementsMatch("audiotagging", "zipformer", {
        {"model", true, std::nullopt},
        {"labels", true, std::nullopt},
    });
    ExpectRequirementsMatch("audio_tagging", "ced", {
        {"model", true, std::nullopt},
        {"labels", true, std::nullopt},
    });
}

TEST(CustomPathRequirementsCatalog, UnknownModelTypesReturnEmpty) {
    EXPECT_TRUE(sherpaonnx::GetCustomModelPathRequirements("stt", "unknown_type").fields.empty());
    EXPECT_TRUE(
        sherpaonnx::GetCustomModelPathRequirements("stt_streaming", "wenet_ctc").fields.empty());
    EXPECT_TRUE(sherpaonnx::GetCustomModelPathRequirements("tts", "unknown_type").fields.empty());
}
