/**
 * sherpa-onnx-stt-offline-config.cpp
 *
 * The one builder of the offline recognizer config (see the header).
 */

#include "sherpa-onnx-stt-offline-config.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

#include "sherpa-onnx-stt-modeling-unit.h"

namespace sherpaonnx {

namespace fs = std::filesystem;

namespace {

/**
 * Sets how hotwords are tokenized: a non-empty `bpeVocab` replaces the detected / custom-config one,
 * and `modelingUnit` ("cjkchar", "bpe", "cjkchar+bpe") replaces the sherpa-onnx default "cjkchar".
 * Returns an error message when the unit is unknown or needs a BPE vocabulary that is missing.
 */
std::optional<std::string> ApplyHotwordsModelingUnit(
    sherpa_onnx::cxx::OfflineModelConfig& modelConfig,
    const std::optional<std::string>& modelingUnit,
    const std::optional<std::string>& bpeVocab,
    bool hasHotwords) {
    if (bpeVocab.has_value() && !bpeVocab->empty()) {
        modelConfig.bpe_vocab = *bpeVocab;
    }
    std::string unit = modelingUnit.value_or("");
    if (unit.empty() && hasHotwords) {
        // No unit given: follow the model, so English BPE models tokenize hotwords as BPE.
        unit = AutoHotwordsModelingUnit(modelConfig.tokens, modelConfig.bpe_vocab);
    }
    if (unit.empty()) {
        return std::nullopt;
    }
    const bool needsBpe = unit == "bpe" || unit == "cjkchar+bpe";
    if (!needsBpe && unit != "cjkchar") {
        return "STT_MODELING_UNIT_INVALID: modelingUnit must be 'cjkchar', 'bpe' or 'cjkchar+bpe', got '" +
            unit + "'";
    }
    if (needsBpe && modelConfig.bpe_vocab.empty()) {
        return "STT_BPE_VOCAB_REQUIRED: modelingUnit '" + unit +
            "' needs bpeVocab (the model's bpe.vocab); none was given or found in the model directory";
    }
    modelConfig.modeling_unit = unit;
    return std::nullopt;
}

/** The family's model paths. False for a kind without an offline config. */
bool ApplyModelPaths(SttModelKind kind, const SttModelPaths& paths,
                     sherpa_onnx::cxx::OfflineModelConfig& m) {
    switch (kind) {
        case SttModelKind::kTransducer:
        case SttModelKind::kNemoTransducer:
            m.transducer.encoder = paths.encoder;
            m.transducer.decoder = paths.decoder;
            m.transducer.joiner = paths.joiner;
            return true;
        case SttModelKind::kParaformer:
            m.paraformer.model = paths.paraformerModel;
            return true;
        case SttModelKind::kNemoCtc:
            m.nemo_ctc.model = paths.ctcModel;
            return true;
        case SttModelKind::kWenetCtc:
            m.wenet_ctc.model = paths.ctcModel;
            return true;
        case SttModelKind::kSenseVoice:
            m.sense_voice.model = paths.ctcModel;
            return true;
        case SttModelKind::kZipformerCtc:
            m.zipformer_ctc.model = paths.ctcModel;
            return true;
        case SttModelKind::kWhisper:
            m.whisper.encoder = paths.whisperEncoder;
            m.whisper.decoder = paths.whisperDecoder;
            return true;
        case SttModelKind::kFunAsrNano:
            m.funasr_nano.encoder_adaptor = paths.funasrEncoderAdaptor;
            m.funasr_nano.llm = paths.funasrLlm;
            m.funasr_nano.embedding = paths.funasrEmbedding;
            m.funasr_nano.tokenizer = paths.funasrTokenizer;
            return true;
        case SttModelKind::kQwen3Asr:
            m.qwen3_asr.conv_frontend = paths.qwen3ConvFrontend;
            m.qwen3_asr.encoder = paths.qwen3Encoder;
            m.qwen3_asr.decoder = paths.qwen3Decoder;
            m.qwen3_asr.tokenizer = paths.qwen3Tokenizer;
            return true;
        case SttModelKind::kCohereTranscribe:
            m.cohere_transcribe.encoder = paths.cohereEncoder;
            m.cohere_transcribe.decoder = paths.cohereDecoder;
            // sherpa-onnx needs a language for every stream (it fails the decode without one);
            // the options below replace this default.
            m.cohere_transcribe.language = "en";
            m.cohere_transcribe.use_punct = true;
            m.cohere_transcribe.use_itn = true;
            return true;
        case SttModelKind::kFireRedAsr:
            m.fire_red_asr.encoder = paths.fireRedEncoder;
            m.fire_red_asr.decoder = paths.fireRedDecoder;
            return true;
        case SttModelKind::kMoonshine:
            m.moonshine.preprocessor = paths.moonshinePreprocessor;
            m.moonshine.encoder = paths.moonshineEncoder;
            m.moonshine.uncached_decoder = paths.moonshineUncachedDecoder;
            m.moonshine.cached_decoder = paths.moonshineCachedDecoder;
            return true;
        case SttModelKind::kMoonshineV2:
            m.moonshine.encoder = paths.moonshineEncoder;
            m.moonshine.merged_decoder = paths.moonshineMergedDecoder;
            return true;
        case SttModelKind::kDolphin:
            m.dolphin.model = paths.dolphinModel;
            return true;
        case SttModelKind::kCanary:
            m.canary.encoder = paths.canaryEncoder;
            m.canary.decoder = paths.canaryDecoder;
            return true;
        case SttModelKind::kOmnilingual:
            m.omnilingual.model = paths.omnilingualModel;
            return true;
        case SttModelKind::kMedAsr:
            m.medasr.model = paths.medasrModel;
            return true;
        case SttModelKind::kTeleSpeechCtc:
            m.telespeech_ctc = paths.telespeechCtcModel;
            return true;
        default:
            return false;
    }
}

/** Model-specific options (only for the loaded model type). */
void ApplyFamilyOptions(SttModelKind kind, const SttOfflineConfigOptions& opts,
                        sherpa_onnx::cxx::OfflineModelConfig& m) {
    switch (kind) {
        case SttModelKind::kWhisper:
            if (const SttWhisperOptions* o = opts.whisper) {
                if (o->language.has_value()) m.whisper.language = *o->language;
                if (o->task.has_value()) m.whisper.task = *o->task;
                if (o->tail_paddings.has_value()) m.whisper.tail_paddings = *o->tail_paddings;
                if (o->enable_token_timestamps.has_value())
                    m.whisper.enable_token_timestamps = *o->enable_token_timestamps;
                if (o->enable_segment_timestamps.has_value())
                    m.whisper.enable_segment_timestamps = *o->enable_segment_timestamps;
            }
            break;
        case SttModelKind::kSenseVoice:
            if (const SttSenseVoiceOptions* o = opts.senseVoice) {
                if (o->language.has_value()) m.sense_voice.language = *o->language;
                if (o->use_itn.has_value()) m.sense_voice.use_itn = *o->use_itn;
            }
            break;
        case SttModelKind::kCanary:
            if (const SttCanaryOptions* o = opts.canary) {
                if (o->src_lang.has_value()) m.canary.src_lang = *o->src_lang;
                if (o->tgt_lang.has_value()) m.canary.tgt_lang = *o->tgt_lang;
                if (o->use_pnc.has_value()) m.canary.use_pnc = *o->use_pnc;
            }
            break;
        case SttModelKind::kFunAsrNano:
            if (const SttFunAsrNanoOptions* o = opts.funasrNano) {
                if (o->system_prompt.has_value()) m.funasr_nano.system_prompt = *o->system_prompt;
                if (o->user_prompt.has_value()) m.funasr_nano.user_prompt = *o->user_prompt;
                if (o->max_new_tokens.has_value()) m.funasr_nano.max_new_tokens = *o->max_new_tokens;
                if (o->temperature.has_value()) m.funasr_nano.temperature = *o->temperature;
                if (o->top_p.has_value()) m.funasr_nano.top_p = *o->top_p;
                if (o->seed.has_value()) m.funasr_nano.seed = *o->seed;
                if (o->language.has_value()) m.funasr_nano.language = *o->language;
                if (o->itn.has_value()) m.funasr_nano.itn = *o->itn;
                if (o->hotwords.has_value()) m.funasr_nano.hotwords = *o->hotwords;
            }
            break;
        case SttModelKind::kQwen3Asr:
            if (const SttQwen3AsrOptions* o = opts.qwen3Asr) {
                if (o->max_total_len.has_value()) m.qwen3_asr.max_total_len = *o->max_total_len;
                if (o->max_new_tokens.has_value()) m.qwen3_asr.max_new_tokens = *o->max_new_tokens;
                if (o->temperature.has_value()) m.qwen3_asr.temperature = *o->temperature;
                if (o->top_p.has_value()) m.qwen3_asr.top_p = *o->top_p;
                if (o->seed.has_value()) m.qwen3_asr.seed = *o->seed;
            }
            break;
        case SttModelKind::kCohereTranscribe:
            if (const SttCohereTranscribeOptions* o = opts.cohereTranscribe) {
                if (o->language.has_value()) m.cohere_transcribe.language = *o->language;
                if (o->use_punct.has_value()) m.cohere_transcribe.use_punct = *o->use_punct;
                if (o->use_itn.has_value()) m.cohere_transcribe.use_itn = *o->use_itn;
            }
            break;
        default:
            break;
    }
}

}  // namespace

bool SttKindSupportsHotwords(SttModelKind kind) {
    return kind == SttModelKind::kTransducer || kind == SttModelKind::kNemoTransducer;
}

std::optional<std::string> ValidateSttHotwordsFile(const std::string& filePath) {
    if (filePath.empty()) return std::nullopt;
    try {
        if (!fs::exists(filePath)) return "Hotwords file does not exist: " + filePath;
        if (!fs::is_regular_file(filePath)) return "Hotwords path is not a file: " + filePath;
        std::ifstream f(filePath, std::ios::binary);
        if (!f) return "Hotwords file is not readable: " + filePath;
        std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        f.close();
        if (content.find('\0') != std::string::npos) return "Hotwords file contains null bytes (not a valid text file).";
        // A letter is an ASCII letter or any byte of a multi-byte UTF-8 character (a lead or
        // continuation byte >= 0x80), so "深度学习" or "Müller" is a valid hotword.
        auto hasLetter = [](const std::string& s) -> bool {
            for (unsigned char uc : s) {
                if (uc >= 0x80 || std::isalpha(uc)) return true;
            }
            return false;
        };
        int validLines = 0;
        std::istringstream stream(content);
        std::string line;
        while (std::getline(stream, line, '\n')) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t start = 0;
            while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) start++;
            size_t end = line.size();
            while (end > start && (line[end - 1] == ' ' || line[end - 1] == '\t')) end--;
            if (start >= end) continue;
            line = line.substr(start, end - start);
            std::string hotwordPart;
            size_t spaceColon = line.rfind(" :");
            if (spaceColon != std::string::npos) {
                std::string scoreStr = line.substr(spaceColon + 2);
                try {
                    (void)std::stof(scoreStr);
                } catch (...) {
                    return "Invalid hotword line (score must be a number after ' :'): " + line.substr(0, std::min(line.size(), size_t(60))) + "…";
                }
                size_t hStart = 0, hEnd = spaceColon;
                while (hStart < hEnd && (line[hStart] == ' ' || line[hStart] == '\t')) hStart++;
                while (hEnd > hStart && (line[hEnd - 1] == ' ' || line[hEnd - 1] == '\t')) hEnd--;
                hotwordPart = line.substr(hStart, hEnd - hStart);
            } else {
                size_t tabPos = line.find('\t');
                if (tabPos != std::string::npos) {
                    std::string afterTab = line.substr(tabPos + 1);
                    try {
                        (void)std::stof(afterTab);
                        return "This file looks like a sentencepiece .vocab file (token<TAB>score). Use a hotwords file instead: one word or phrase per line, optional ' :score' at end.";
                    } catch (...) {}
                }
                hotwordPart = line;
            }
            if (hotwordPart.empty()) return "Invalid hotword line (empty hotword): " + line.substr(0, std::min(line.size(), size_t(60))) + "…";
            if (!hasLetter(hotwordPart))
                return "Invalid hotword line (must contain at least one letter): " + line.substr(0, std::min(line.size(), size_t(60))) + "…";
            validLines++;
        }
        if (validLines == 0) return "Hotwords file has no valid lines (one hotword or phrase per line, UTF-8 text).";
        return std::nullopt;
    } catch (const std::exception& e) {
        return std::string("Failed to read hotwords file: ") + e.what();
    }
}

bool OfflineConfigSupportsKind(SttModelKind kind) {
    sherpa_onnx::cxx::OfflineModelConfig scratch;
    return ApplyModelPaths(kind, SttModelPaths{}, scratch);
}

std::optional<std::string> FillOfflineModelConfig(SttModelKind kind, const SttModelPaths& paths,
                                                  const SttOfflineConfigOptions& opts,
                                                  sherpa_onnx::cxx::OfflineRecognizerConfig* config) {
    sherpa_onnx::cxx::OfflineModelConfig& m = config->model_config;
    if (!ApplyModelPaths(kind, paths, m)) {
        return std::string("Unsupported STT model kind");
    }

    if (!paths.tokens.empty()) {
        m.tokens = paths.tokens;
    }
    if (!paths.bpeVocab.empty()) {
        m.bpe_vocab = paths.bpeVocab;
    }
    const bool hasHotwords = opts.hotwordsFile.has_value() && !opts.hotwordsFile->empty();
    if (auto unitErr = ApplyHotwordsModelingUnit(m, opts.modelingUnit, opts.bpeVocab, hasHotwords)) {
        return unitErr;
    }

    ApplyFamilyOptions(kind, opts, m);

    if (hasHotwords) {
        if (!SttKindSupportsHotwords(kind)) {
            return std::string(
                "STT_HOTWORDS_UNSUPPORTED: Hotwords are only supported for transducer models "
                "(transducer, nemo_transducer). Current model type is not transducer.");
        }
        if (auto validateErr = ValidateSttHotwordsFile(*opts.hotwordsFile)) {
            return "STT_HOTWORDS_FILE_INVALID: " + *validateErr;
        }
    }

    config->decoding_method = "greedy_search";
    m.num_threads = opts.numThreads.value_or(1);
    if (hasHotwords) {
        config->hotwords_file = *opts.hotwordsFile;
        config->decoding_method = "modified_beam_search";
        config->max_active_paths = std::max(4, config->max_active_paths);
    }
    if (opts.hotwordsScore.has_value()) {
        config->hotwords_score = *opts.hotwordsScore;
    }
    if (opts.ruleFsts.has_value() && !opts.ruleFsts->empty()) {
        config->rule_fsts = *opts.ruleFsts;
    }
    if (opts.ruleFars.has_value() && !opts.ruleFars->empty()) {
        config->rule_fars = *opts.ruleFars;
    }
    return std::nullopt;
}

}  // namespace sherpaonnx
