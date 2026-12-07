/**
 * sherpa-onnx-stt-engine-wrapper.cpp
 *
 * Purpose: Wraps the sherpa-onnx C++ OfflineRecognizer . Builds config from SttModelPaths,
 * creates/destroys recognizer and streams, runs recognition and returns results. Used by SherpaOnnx+STT.mm.
 */

#include "sherpa-onnx-stt-engine-wrapper.h"
#include "ort/ProviderError.h"
#include "ort/ProviderLadder.h"
#include "../ort/OomInjection.h"
#include "sherpa-onnx-stt-modeling-unit.h"
#include "sherpa-onnx-stt-native-guard.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-validate-stt.h"
#include "sherpa-onnx-stt-online-guard.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include <cstdio>
#ifdef __ANDROID__
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:stt", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "SherpaOnnx:stt", __VA_ARGS__)
#elif defined(__APPLE__)
#define LOGI(...) do { std::fprintf(stderr, "[SherpaOnnx:stt] "); std::fprintf(stderr, __VA_ARGS__); std::fprintf(stderr, "\n"); } while (0)
#define LOGE(...) LOGI(__VA_ARGS__)
#else
#define LOGI(...) ((void)0)
#define LOGE(...) ((void)0)
#endif

// Use C++17 filesystem (podspec enforces C++17)
#include <filesystem>
namespace fs = std::filesystem;

// sherpa-onnx headers - use C++ API (RAII wrapper around C API)
#include "sherpa-onnx/c-api/cxx-api.h"

namespace sherpaonnx {

namespace {

bool HasLiveRecognizerHandle(
    const std::optional<sherpa_onnx::cxx::OfflineRecognizer>& recognizer
) {
    return recognizer.has_value() && recognizer->Get() != nullptr;
}

/** Qwen3-ASR reads hotwords from the stream option "hotwords" (comma-separated), not from hotwords_file. */
static std::string NormalizeQwen3HotwordsCsv(const std::string& s) {
    if (s.empty()) return "";
    std::string flat;
    flat.reserve(s.size());
    for (unsigned char uc : s) {
        char c = static_cast<char>(uc);
        if (c == '\n' || c == '\r') flat += ',';
        else flat += c;
    }
    std::vector<std::string> parts;
    std::istringstream iss(flat);
    std::string part;
    while (std::getline(iss, part, ',')) {
        size_t a = part.find_first_not_of(" \t");
        if (a == std::string::npos) continue;
        size_t b = part.find_last_not_of(" \t");
        parts.push_back(part.substr(a, b - a + 1));
    }
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += ',';
        out += parts[i];
    }
    return out;
}

}  // namespace

// Hotwords are supported for transducer and NeMo transducer (sherpa-onnx; NeMo: #3077).
static bool SupportsHotwords(sherpaonnx::SttModelKind kind) {
    return kind == sherpaonnx::SttModelKind::kTransducer || kind == sherpaonnx::SttModelKind::kNemoTransducer;
}

// Returns error message if hotwords file is invalid, else empty optional.
static std::optional<std::string> ValidateHotwordsFile(const std::string& filePath) {
    if (filePath.empty()) return std::nullopt;
    try {
        if (!fs::exists(filePath)) return "Hotwords file does not exist: " + filePath;
        if (!fs::is_regular_file(filePath)) return "Hotwords path is not a file: " + filePath;
        std::ifstream f(filePath, std::ios::binary);
        if (!f) return "Hotwords file is not readable: " + filePath;
        std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        f.close();
        if (content.find('\0') != std::string::npos) return "Hotwords file contains null bytes (not a valid text file).";
        auto hasLetter = [](const std::string& s) -> bool {
            for (unsigned char uc : s) {
                if (std::isalpha(uc)) return true;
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

// PIMPL pattern implementation
/**
 * Sets how hotwords are tokenized: a non-empty `bpeVocab` replaces the detected / custom-config one,
 * and `modelingUnit` ("cjkchar", "bpe", "cjkchar+bpe") replaces the sherpa-onnx default "cjkchar".
 * Returns an error message when the unit is unknown or needs a BPE vocabulary that is missing.
 */
static std::optional<std::string> ApplyHotwordsModelingUnit(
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

class SttWrapper::Impl {
public:
    bool initialized = false;
    std::string modelDir;
    sherpaonnx::SttModelKind currentModelKind = sherpaonnx::SttModelKind::kUnknown;
    std::optional<sherpa_onnx::cxx::OfflineRecognizer> recognizer;
    std::optional<sherpa_onnx::cxx::OfflineRecognizerConfig> lastConfig;
    std::string qwen3_hotwords_csv;
    /** The execution provider that runs (the attempt that created the engine). */
    std::string executionProvider = "cpu";
};

SttWrapper::SttWrapper() : pImpl(std::make_unique<Impl>()) {
    LOGI("SttWrapper created");
}

namespace {

// Upstream calls exit(-1) when a streaming transducer reaches the offline
// recognizer. Check the encoder first and return a coded error instead.
bool GuardOfflineTransducer(SttModelKind kind, const SttModelPaths& paths, std::string& error) {
    if (kind != SttModelKind::kTransducer && kind != SttModelKind::kNemoTransducer) {
        return true;
    }
    const auto guard =
        sherpaonnx::stt::online_guard::GuardTransducerOfflineCompatibility(paths, "");
    if (!guard.passed) {
        error = guard.error;
        return false;
    }
    return true;
}

}  // namespace

SttWrapper::~SttWrapper() {
    release();
    LOGI("SttWrapper destroyed");
}

namespace {
/**
 * The model kinds sherpa-onnx's offline recognizer builds with `provider == "qnn"`
 * (offline-recognizer-impl.cc). For any other kind it exits the process.
 */
bool SherpaHasQnnPath(SttModelKind kind) {
    switch (kind) {
        case SttModelKind::kSenseVoice:
        case SttModelKind::kTransducer:
        case SttModelKind::kNemoTransducer:
        case SttModelKind::kZipformerCtc:
        case SttModelKind::kParaformer:
        case SttModelKind::kNemoCtc:
        case SttModelKind::kWhisper:
        case SttModelKind::kMoonshine:
            return true;
        default:
            return false;
    }
}
}  // namespace

SttInitializeResult SttWrapper::initialize(
    const std::string& modelDir,
    const std::string& quantization,
    const std::optional<std::string>& modelType,
    bool debug,
    const std::optional<std::string>& hotwordsFile,
    const std::optional<float>& hotwordsScore,
    const std::optional<int32_t>& numThreads,
    const std::optional<std::string>& provider,
    const std::optional<std::string>& ruleFsts,
    const std::optional<std::string>& ruleFars,
    const std::optional<float>& dither,
    const SttWhisperOptions* whisperOpts,
    const SttSenseVoiceOptions* senseVoiceOpts,
    const SttCanaryOptions* canaryOpts,
    const SttFunAsrNanoOptions* funasrNanoOpts,
    const SttQwen3AsrOptions* qwen3AsrOpts,
    const SttCohereTranscribeOptions* cohereTranscribeOpts,
    const std::optional<std::string>& modelingUnit,
    const std::optional<std::string>& bpeVocab
) {
    SttInitializeResult result;
    result.success = false;

    if (pImpl->initialized) {
        release();
    }

    if (modelDir.empty()) {
        result.error = "Model directory is empty";
        LOGE("%s", result.error.c_str());
        return result;
    }

    try {
        sherpa_onnx::cxx::OfflineRecognizerConfig config;
        config.feat_config.sample_rate = 16000;
        config.feat_config.feature_dim = 80;

        const std::string detectModelType =
            (modelType.has_value() && !modelType->empty()) ? *modelType : "auto";
        auto detect = DetectSttModel(
            std::optional<std::string>(modelDir),
            std::nullopt,
            detectModelType,
            quantization,
            debug);
        if (!detect.ok) {
            result.error = detect.error;
            LOGE("%s", result.error.c_str());
            return result;
        }

        if (!GuardOfflineTransducer(detect.selectedKind, detect.paths, result.error)) {
            LOGE("%s", result.error.c_str());
            return result;
        }

        switch (detect.selectedKind) {
            case SttModelKind::kTransducer:
            case SttModelKind::kNemoTransducer:
                config.model_config.transducer.encoder = detect.paths.encoder;
                config.model_config.transducer.decoder = detect.paths.decoder;
                config.model_config.transducer.joiner = detect.paths.joiner;
                break;
            case SttModelKind::kParaformer:
                config.model_config.paraformer.model = detect.paths.paraformerModel;
                break;
            case SttModelKind::kNemoCtc:
                config.model_config.nemo_ctc.model = detect.paths.ctcModel;
                break;
            case SttModelKind::kWenetCtc:
                config.model_config.wenet_ctc.model = detect.paths.ctcModel;
                break;
            case SttModelKind::kSenseVoice:
                config.model_config.sense_voice.model = detect.paths.ctcModel;
                break;
            case SttModelKind::kZipformerCtc:
                config.model_config.zipformer_ctc.model = detect.paths.ctcModel;
                break;
            case SttModelKind::kWhisper:
                config.model_config.whisper.encoder = detect.paths.whisperEncoder;
                config.model_config.whisper.decoder = detect.paths.whisperDecoder;
                break;
            case SttModelKind::kFunAsrNano:
                config.model_config.funasr_nano.encoder_adaptor = detect.paths.funasrEncoderAdaptor;
                config.model_config.funasr_nano.llm = detect.paths.funasrLlm;
                config.model_config.funasr_nano.embedding = detect.paths.funasrEmbedding;
                config.model_config.funasr_nano.tokenizer = detect.paths.funasrTokenizer;
                break;
            case SttModelKind::kQwen3Asr:
                config.model_config.qwen3_asr.conv_frontend = detect.paths.qwen3ConvFrontend;
                config.model_config.qwen3_asr.encoder = detect.paths.qwen3Encoder;
                config.model_config.qwen3_asr.decoder = detect.paths.qwen3Decoder;
                config.model_config.qwen3_asr.tokenizer = detect.paths.qwen3Tokenizer;
                break;
            case SttModelKind::kCohereTranscribe:
                config.model_config.cohere_transcribe.encoder = detect.paths.cohereEncoder;
                config.model_config.cohere_transcribe.decoder = detect.paths.cohereDecoder;
                config.model_config.cohere_transcribe.language = "en";
                config.model_config.cohere_transcribe.use_punct = true;
                config.model_config.cohere_transcribe.use_itn = true;
                break;
            case SttModelKind::kFireRedAsr:
                config.model_config.fire_red_asr.encoder = detect.paths.fireRedEncoder;
                config.model_config.fire_red_asr.decoder = detect.paths.fireRedDecoder;
                break;
            case SttModelKind::kMoonshine:
                config.model_config.moonshine.preprocessor = detect.paths.moonshinePreprocessor;
                config.model_config.moonshine.encoder = detect.paths.moonshineEncoder;
                config.model_config.moonshine.uncached_decoder = detect.paths.moonshineUncachedDecoder;
                config.model_config.moonshine.cached_decoder = detect.paths.moonshineCachedDecoder;
                break;
            case SttModelKind::kMoonshineV2:
                config.model_config.moonshine.encoder = detect.paths.moonshineEncoder;
                config.model_config.moonshine.merged_decoder = detect.paths.moonshineMergedDecoder;
                break;
            case SttModelKind::kDolphin:
                config.model_config.dolphin.model = detect.paths.dolphinModel;
                break;
            case SttModelKind::kCanary:
                config.model_config.canary.encoder = detect.paths.canaryEncoder;
                config.model_config.canary.decoder = detect.paths.canaryDecoder;
                break;
            case SttModelKind::kOmnilingual:
                config.model_config.omnilingual.model = detect.paths.omnilingualModel;
                break;
            case SttModelKind::kMedAsr:
                config.model_config.medasr.model = detect.paths.medasrModel;
                break;
            case SttModelKind::kTeleSpeechCtc:
                config.model_config.telespeech_ctc = detect.paths.telespeechCtcModel;
                break;
            case SttModelKind::kUnknown:
            default:
                result.error = "No compatible model type detected in " + modelDir;
                LOGE("%s", result.error.c_str());
                return result;
        }

        if (!detect.paths.tokens.empty()) {
            config.model_config.tokens = detect.paths.tokens;
        }
        if (!detect.paths.bpeVocab.empty()) {
            config.model_config.bpe_vocab = detect.paths.bpeVocab;
        }
        if (auto unitErr = ApplyHotwordsModelingUnit(config.model_config, modelingUnit, bpeVocab,
                                                   hotwordsFile.has_value() && !hotwordsFile->empty())) {
            result.error = *unitErr;
            LOGE("%s", result.error.c_str());
            return result;
        }

        // Apply model-specific options (only for the loaded model type).
        switch (detect.selectedKind) {
            case SttModelKind::kWhisper:
                if (whisperOpts) {
                    if (whisperOpts->language.has_value())
                        config.model_config.whisper.language = *whisperOpts->language;
                    if (whisperOpts->task.has_value())
                        config.model_config.whisper.task = *whisperOpts->task;
                    if (whisperOpts->tail_paddings.has_value())
                        config.model_config.whisper.tail_paddings = *whisperOpts->tail_paddings;
                    if (whisperOpts->enable_token_timestamps.has_value())
                        config.model_config.whisper.enable_token_timestamps =
                            *whisperOpts->enable_token_timestamps;
                    if (whisperOpts->enable_segment_timestamps.has_value())
                        config.model_config.whisper.enable_segment_timestamps =
                            *whisperOpts->enable_segment_timestamps;
                }
                break;
            case SttModelKind::kSenseVoice:
                if (senseVoiceOpts) {
                    if (senseVoiceOpts->language.has_value())
                        config.model_config.sense_voice.language = *senseVoiceOpts->language;
                    if (senseVoiceOpts->use_itn.has_value())
                        config.model_config.sense_voice.use_itn = *senseVoiceOpts->use_itn;
                }
                break;
            case SttModelKind::kCanary:
                if (canaryOpts) {
                    if (canaryOpts->src_lang.has_value())
                        config.model_config.canary.src_lang = *canaryOpts->src_lang;
                    if (canaryOpts->tgt_lang.has_value())
                        config.model_config.canary.tgt_lang = *canaryOpts->tgt_lang;
                    if (canaryOpts->use_pnc.has_value())
                        config.model_config.canary.use_pnc = *canaryOpts->use_pnc;
                }
                break;
            case SttModelKind::kFunAsrNano:
                if (funasrNanoOpts) {
                    if (funasrNanoOpts->system_prompt.has_value())
                        config.model_config.funasr_nano.system_prompt = *funasrNanoOpts->system_prompt;
                    if (funasrNanoOpts->user_prompt.has_value())
                        config.model_config.funasr_nano.user_prompt = *funasrNanoOpts->user_prompt;
                    if (funasrNanoOpts->max_new_tokens.has_value())
                        config.model_config.funasr_nano.max_new_tokens = *funasrNanoOpts->max_new_tokens;
                    if (funasrNanoOpts->temperature.has_value())
                        config.model_config.funasr_nano.temperature = *funasrNanoOpts->temperature;
                    if (funasrNanoOpts->top_p.has_value())
                        config.model_config.funasr_nano.top_p = *funasrNanoOpts->top_p;
                    if (funasrNanoOpts->seed.has_value())
                        config.model_config.funasr_nano.seed = *funasrNanoOpts->seed;
                    if (funasrNanoOpts->language.has_value())
                        config.model_config.funasr_nano.language = *funasrNanoOpts->language;
                    if (funasrNanoOpts->itn.has_value())
                        config.model_config.funasr_nano.itn = *funasrNanoOpts->itn;
                    if (funasrNanoOpts->hotwords.has_value())
                        config.model_config.funasr_nano.hotwords = *funasrNanoOpts->hotwords;
                }
                break;
            case SttModelKind::kQwen3Asr:
                if (qwen3AsrOpts) {
                    if (qwen3AsrOpts->max_total_len.has_value())
                        config.model_config.qwen3_asr.max_total_len = *qwen3AsrOpts->max_total_len;
                    if (qwen3AsrOpts->max_new_tokens.has_value())
                        config.model_config.qwen3_asr.max_new_tokens = *qwen3AsrOpts->max_new_tokens;
                    if (qwen3AsrOpts->temperature.has_value())
                        config.model_config.qwen3_asr.temperature = *qwen3AsrOpts->temperature;
                    if (qwen3AsrOpts->top_p.has_value())
                        config.model_config.qwen3_asr.top_p = *qwen3AsrOpts->top_p;
                    if (qwen3AsrOpts->seed.has_value())
                        config.model_config.qwen3_asr.seed = *qwen3AsrOpts->seed;
                }
                break;
            case SttModelKind::kCohereTranscribe:
                if (cohereTranscribeOpts) {
                    if (cohereTranscribeOpts->language.has_value())
                        config.model_config.cohere_transcribe.language = *cohereTranscribeOpts->language;
                    if (cohereTranscribeOpts->use_punct.has_value())
                        config.model_config.cohere_transcribe.use_punct = *cohereTranscribeOpts->use_punct;
                    if (cohereTranscribeOpts->use_itn.has_value())
                        config.model_config.cohere_transcribe.use_itn = *cohereTranscribeOpts->use_itn;
                }
                break;
            default:
                break;
        }

        if (hotwordsFile.has_value() && !hotwordsFile->empty()) {
            if (!SupportsHotwords(detect.selectedKind)) {
                result.success = false;
                result.error = "STT_HOTWORDS_UNSUPPORTED: Hotwords are only supported for transducer models (transducer, nemo_transducer). Current model type is not transducer.";
                LOGE("%s", result.error.c_str());
                return result;
            }
            auto validateErr = ValidateHotwordsFile(*hotwordsFile);
            if (validateErr.has_value()) {
                result.success = false;
                result.error = "STT_HOTWORDS_FILE_INVALID: " + *validateErr;
                LOGE("%s", result.error.c_str());
                return result;
            }
        }

        config.decoding_method = "greedy_search";
        config.model_config.num_threads = numThreads.value_or(1);
        const std::string requestedProvider = provider.value_or("cpu");
        if (hotwordsFile.has_value() && !hotwordsFile->empty()) {
            config.hotwords_file = *hotwordsFile;
            config.decoding_method = "modified_beam_search";
            config.max_active_paths = std::max(4, config.max_active_paths);
        }
        if (hotwordsScore.has_value()) {
            config.hotwords_score = *hotwordsScore;
        }
        if (ruleFsts.has_value() && !ruleFsts->empty()) {
            config.rule_fsts = *ruleFsts;
        }
        if (ruleFars.has_value() && !ruleFars->empty()) {
            config.rule_fars = *ruleFars;
        }
        (void)dither;  // FeatureConfig in bundled cxx-api.h has no dither; reserve for future use

        bool isWhisperModel = detect.selectedKind == SttModelKind::kWhisper &&
            !config.model_config.whisper.encoder.empty() && !config.model_config.whisper.decoder.empty();
        pImpl->qwen3_hotwords_csv.clear();
        if (detect.selectedKind == SttModelKind::kQwen3Asr && qwen3AsrOpts &&
            qwen3AsrOpts->hotwords.has_value() && !qwen3AsrOpts->hotwords->empty()) {
            pImpl->qwen3_hotwords_csv = NormalizeQwen3HotwordsCsv(*qwen3AsrOpts->hotwords);
        }

        if (isWhisperModel) {
            LOGI("Initializing Whisper model with encoder: %s, decoder: %s", config.model_config.whisper.encoder.c_str(), config.model_config.whisper.decoder.c_str());
        } else if (detect.selectedKind == SttModelKind::kQwen3Asr) {
            LOGI("Initializing Qwen3 ASR: conv=%s encoder=%s decoder=%s tokenizer=%s",
                 config.model_config.qwen3_asr.conv_frontend.c_str(),
                 config.model_config.qwen3_asr.encoder.c_str(),
                 config.model_config.qwen3_asr.decoder.c_str(),
                 config.model_config.qwen3_asr.tokenizer.c_str());
        } else if (detect.selectedKind == SttModelKind::kCohereTranscribe) {
            LOGI("Initializing Cohere Transcribe: encoder=%s decoder=%s language=%s",
                 config.model_config.cohere_transcribe.encoder.c_str(),
                 config.model_config.cohere_transcribe.decoder.c_str(),
                 config.model_config.cohere_transcribe.language.c_str());
        } else {
            LOGI("Initializing non-Whisper model");
        }
        try {
            const auto ladder = sherpa_onnx::RunProviderLadder(
                requestedProvider, "stt",
                [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
                    config.model_config.provider = step.engine_provider;
                    SHERPAONNX_INJECT_OOM("stt", kInit);
                    auto created = sherpa_onnx::cxx::OfflineRecognizer::Create(config);
                    if (created.Get() == nullptr) {
                        *error = "OfflineRecognizer::Create returned null";
                        return false;
                    }
                    pImpl->recognizer = std::move(created);
                    return true;
                },
                    sherpa_onnx::EngineTraits(sherpa_onnx::EngineKind::kSherpa,
                                              SherpaHasQnnPath(detect.selectedKind)));
            result.providerReport = ladder.ReportJson();
            if (!ladder.ok) {
                // Out of memory ends the attempt list and keeps its code.
                result.error = ladder.out_of_memory
                    ? std::string(kSttErrorOutOfMemory) +
                          ": Not enough memory to load the speech-to-text model: " + ladder.error
                    : ladder.error;
                result.success = false;
                LOGE("[SherpaOnnx:init] stt Create Get()==null branch=reject");
                return result;
            }
            pImpl->executionProvider = ladder.execution_provider;
            result.executionProvider = ladder.execution_provider;
            LOGI("[SherpaOnnx:init] stt Create Get() ok");
        } catch (const std::bad_alloc& e) {
            LOGE("Out of memory creating recognizer: %s", e.what());
            result.success = false;
            result.error = std::string(kSttErrorOutOfMemory) +
                           ": Not enough memory to load the speech-to-text model: " + e.what();
            return result;
        } catch (const std::exception& e) {
            LOGE("Failed to create recognizer: %s", e.what());
            result.success = false;
            // An allocation failure ONNX Runtime caught and rethrew as text is out of memory too.
            result.error = IsOutOfMemory(e)
                ? std::string(kSttErrorOutOfMemory) +
                      ": Not enough memory to load the speech-to-text model: " + e.what()
                : std::string("STT_INIT_FAILED: ") + e.what();
            return result;
        } catch (...) {
            LOGE("Unknown exception during recognizer creation");
            result.success = false;
            result.error = "STT_INIT_FAILED: Unknown exception during recognizer creation";
            return result;
        }

        pImpl->lastConfig = config;
        pImpl->modelDir = modelDir;
        pImpl->currentModelKind = detect.selectedKind;
        pImpl->initialized = true;

        result.success = true;
        result.detectedModels = detect.detectedModels;
        result.modelType = detect.detectedModels.empty() ? "" : detect.detectedModels[0].type;
        result.decodingMethod = config.decoding_method;
        return result;
    } catch (const std::exception& e) {
        result.error = std::string("Exception during initialization: ") + e.what();
        LOGE("%s", result.error.c_str());
        return result;
    } catch (...) {
        result.error = "Unknown exception during initialization";
        LOGE("%s", result.error.c_str());
        return result;
    }
}

const std::string& SttWrapper::executionProvider() const {
    return pImpl->executionProvider;
}

SttInitializeResult SttWrapper::initializeCustom(
    const std::string& modelType,
    const SttModelPaths& paths,
    bool debug,
    const std::optional<std::string>& hotwordsFile,
    const std::optional<float>& hotwordsScore,
    const std::optional<int32_t>& numThreads,
    const std::optional<std::string>& provider,
    const std::optional<std::string>& ruleFsts,
    const std::optional<std::string>& ruleFars,
    const std::optional<float>& dither,
    const SttWhisperOptions* whisperOpts,
    const SttSenseVoiceOptions* senseVoiceOpts,
    const SttCanaryOptions* canaryOpts,
    const SttFunAsrNanoOptions* funasrNanoOpts,
    const SttQwen3AsrOptions* qwen3AsrOpts,
    const SttCohereTranscribeOptions* cohereTranscribeOpts,
    const std::optional<std::string>& modelingUnit,
    const std::optional<std::string>& bpeVocab
) {
    SttInitializeResult result;
    result.success = false;
    (void)debug;

    if (pImpl->initialized) {
        release();
    }

    const SttModelKind selectedKind = ParseSttModelType(modelType);
    if (selectedKind == SttModelKind::kUnknown) {
        result.error = "Unsupported custom STT model type: " + modelType;
        LOGE("%s", result.error.c_str());
        return result;
    }

    auto validation = ValidateSttPaths(selectedKind, paths, "custom");
    if (!validation.ok) {
        result.error = validation.error;
        LOGE("%s", result.error.c_str());
        return result;
    }

    SttDetectResult detect;
    detect.ok = true;
    detect.selectedKind = selectedKind;
    detect.paths = paths;
    detect.detectedModels.push_back({modelType, "custom"});

    try {
        sherpa_onnx::cxx::OfflineRecognizerConfig config;
        config.feat_config.sample_rate = 16000;
        config.feat_config.feature_dim = 80;

        if (!GuardOfflineTransducer(detect.selectedKind, detect.paths, result.error)) {
            LOGE("%s", result.error.c_str());
            return result;
        }

        switch (detect.selectedKind) {
            case SttModelKind::kTransducer:
            case SttModelKind::kNemoTransducer:
                config.model_config.transducer.encoder = detect.paths.encoder;
                config.model_config.transducer.decoder = detect.paths.decoder;
                config.model_config.transducer.joiner = detect.paths.joiner;
                break;
            case SttModelKind::kParaformer:
                config.model_config.paraformer.model = detect.paths.paraformerModel;
                break;
            case SttModelKind::kNemoCtc:
                config.model_config.nemo_ctc.model = detect.paths.ctcModel;
                break;
            case SttModelKind::kWenetCtc:
                config.model_config.wenet_ctc.model = detect.paths.ctcModel;
                break;
            case SttModelKind::kSenseVoice:
                config.model_config.sense_voice.model = detect.paths.ctcModel;
                break;
            case SttModelKind::kZipformerCtc:
                config.model_config.zipformer_ctc.model = detect.paths.ctcModel;
                break;
            case SttModelKind::kWhisper:
                config.model_config.whisper.encoder = detect.paths.whisperEncoder;
                config.model_config.whisper.decoder = detect.paths.whisperDecoder;
                break;
            case SttModelKind::kFunAsrNano:
                config.model_config.funasr_nano.encoder_adaptor = detect.paths.funasrEncoderAdaptor;
                config.model_config.funasr_nano.llm = detect.paths.funasrLlm;
                config.model_config.funasr_nano.embedding = detect.paths.funasrEmbedding;
                config.model_config.funasr_nano.tokenizer = detect.paths.funasrTokenizer;
                break;
            case SttModelKind::kQwen3Asr:
                config.model_config.qwen3_asr.conv_frontend = detect.paths.qwen3ConvFrontend;
                config.model_config.qwen3_asr.encoder = detect.paths.qwen3Encoder;
                config.model_config.qwen3_asr.decoder = detect.paths.qwen3Decoder;
                config.model_config.qwen3_asr.tokenizer = detect.paths.qwen3Tokenizer;
                break;
            case SttModelKind::kCohereTranscribe:
                config.model_config.cohere_transcribe.encoder = detect.paths.cohereEncoder;
                config.model_config.cohere_transcribe.decoder = detect.paths.cohereDecoder;
                break;
            case SttModelKind::kFireRedAsr:
                config.model_config.fire_red_asr.encoder = detect.paths.fireRedEncoder;
                config.model_config.fire_red_asr.decoder = detect.paths.fireRedDecoder;
                break;
            case SttModelKind::kMoonshine:
                config.model_config.moonshine.preprocessor = detect.paths.moonshinePreprocessor;
                config.model_config.moonshine.encoder = detect.paths.moonshineEncoder;
                config.model_config.moonshine.uncached_decoder = detect.paths.moonshineUncachedDecoder;
                config.model_config.moonshine.cached_decoder = detect.paths.moonshineCachedDecoder;
                break;
            case SttModelKind::kMoonshineV2:
                config.model_config.moonshine.encoder = detect.paths.moonshineEncoder;
                config.model_config.moonshine.merged_decoder = detect.paths.moonshineMergedDecoder;
                break;
            case SttModelKind::kDolphin:
                config.model_config.dolphin.model = detect.paths.dolphinModel;
                break;
            case SttModelKind::kCanary:
                config.model_config.canary.encoder = detect.paths.canaryEncoder;
                config.model_config.canary.decoder = detect.paths.canaryDecoder;
                break;
            case SttModelKind::kOmnilingual:
                config.model_config.omnilingual.model = detect.paths.omnilingualModel;
                break;
            case SttModelKind::kMedAsr:
                config.model_config.medasr.model = detect.paths.medasrModel;
                break;
            case SttModelKind::kTeleSpeechCtc:
                config.model_config.telespeech_ctc = detect.paths.telespeechCtcModel;
                break;
            default:
                result.error = "Unsupported custom STT model kind";
                return result;
        }

        if (!detect.paths.tokens.empty()) {
            config.model_config.tokens = detect.paths.tokens;
        }
        if (!detect.paths.bpeVocab.empty()) {
            config.model_config.bpe_vocab = detect.paths.bpeVocab;
        }
        if (auto unitErr = ApplyHotwordsModelingUnit(config.model_config, modelingUnit, bpeVocab,
                                                   hotwordsFile.has_value() && !hotwordsFile->empty())) {
            result.error = *unitErr;
            LOGE("%s", result.error.c_str());
            return result;
        }

        switch (detect.selectedKind) {
            case SttModelKind::kWhisper:
                if (whisperOpts) {
                    if (whisperOpts->language.has_value())
                        config.model_config.whisper.language = *whisperOpts->language;
                    if (whisperOpts->task.has_value())
                        config.model_config.whisper.task = *whisperOpts->task;
                    if (whisperOpts->tail_paddings.has_value())
                        config.model_config.whisper.tail_paddings = *whisperOpts->tail_paddings;
                    if (whisperOpts->enable_token_timestamps.has_value())
                        config.model_config.whisper.enable_token_timestamps =
                            *whisperOpts->enable_token_timestamps;
                    if (whisperOpts->enable_segment_timestamps.has_value())
                        config.model_config.whisper.enable_segment_timestamps =
                            *whisperOpts->enable_segment_timestamps;
                }
                break;
            case SttModelKind::kSenseVoice:
                if (senseVoiceOpts) {
                    if (senseVoiceOpts->language.has_value())
                        config.model_config.sense_voice.language = *senseVoiceOpts->language;
                    if (senseVoiceOpts->use_itn.has_value())
                        config.model_config.sense_voice.use_itn = *senseVoiceOpts->use_itn;
                }
                break;
            case SttModelKind::kCanary:
                if (canaryOpts) {
                    if (canaryOpts->src_lang.has_value())
                        config.model_config.canary.src_lang = *canaryOpts->src_lang;
                    if (canaryOpts->tgt_lang.has_value())
                        config.model_config.canary.tgt_lang = *canaryOpts->tgt_lang;
                    if (canaryOpts->use_pnc.has_value())
                        config.model_config.canary.use_pnc = *canaryOpts->use_pnc;
                }
                break;
            case SttModelKind::kFunAsrNano:
                if (funasrNanoOpts) {
                    if (funasrNanoOpts->system_prompt.has_value())
                        config.model_config.funasr_nano.system_prompt = *funasrNanoOpts->system_prompt;
                    if (funasrNanoOpts->user_prompt.has_value())
                        config.model_config.funasr_nano.user_prompt = *funasrNanoOpts->user_prompt;
                    if (funasrNanoOpts->max_new_tokens.has_value())
                        config.model_config.funasr_nano.max_new_tokens = *funasrNanoOpts->max_new_tokens;
                    if (funasrNanoOpts->temperature.has_value())
                        config.model_config.funasr_nano.temperature = *funasrNanoOpts->temperature;
                    if (funasrNanoOpts->top_p.has_value())
                        config.model_config.funasr_nano.top_p = *funasrNanoOpts->top_p;
                    if (funasrNanoOpts->seed.has_value())
                        config.model_config.funasr_nano.seed = *funasrNanoOpts->seed;
                    if (funasrNanoOpts->language.has_value())
                        config.model_config.funasr_nano.language = *funasrNanoOpts->language;
                    if (funasrNanoOpts->itn.has_value())
                        config.model_config.funasr_nano.itn = *funasrNanoOpts->itn;
                    if (funasrNanoOpts->hotwords.has_value())
                        config.model_config.funasr_nano.hotwords = *funasrNanoOpts->hotwords;
                }
                break;
            case SttModelKind::kQwen3Asr:
                if (qwen3AsrOpts) {
                    if (qwen3AsrOpts->max_total_len.has_value())
                        config.model_config.qwen3_asr.max_total_len = *qwen3AsrOpts->max_total_len;
                    if (qwen3AsrOpts->max_new_tokens.has_value())
                        config.model_config.qwen3_asr.max_new_tokens = *qwen3AsrOpts->max_new_tokens;
                    if (qwen3AsrOpts->temperature.has_value())
                        config.model_config.qwen3_asr.temperature = *qwen3AsrOpts->temperature;
                    if (qwen3AsrOpts->top_p.has_value())
                        config.model_config.qwen3_asr.top_p = *qwen3AsrOpts->top_p;
                    if (qwen3AsrOpts->seed.has_value())
                        config.model_config.qwen3_asr.seed = *qwen3AsrOpts->seed;
                }
                break;
            case SttModelKind::kCohereTranscribe:
                if (cohereTranscribeOpts) {
                    if (cohereTranscribeOpts->language.has_value())
                        config.model_config.cohere_transcribe.language = *cohereTranscribeOpts->language;
                    if (cohereTranscribeOpts->use_punct.has_value())
                        config.model_config.cohere_transcribe.use_punct = *cohereTranscribeOpts->use_punct;
                    if (cohereTranscribeOpts->use_itn.has_value())
                        config.model_config.cohere_transcribe.use_itn = *cohereTranscribeOpts->use_itn;
                }
                break;
            default:
                break;
        }

        if (hotwordsFile.has_value() && !hotwordsFile->empty()) {
            if (!SupportsHotwords(detect.selectedKind)) {
                result.error = "STT_HOTWORDS_UNSUPPORTED: Hotwords are only supported for transducer models (transducer, nemo_transducer).";
                return result;
            }
            auto validateErr = ValidateHotwordsFile(*hotwordsFile);
            if (validateErr.has_value()) {
                result.error = "STT_HOTWORDS_FILE_INVALID: " + *validateErr;
                return result;
            }
        }

        config.decoding_method = "greedy_search";
        config.model_config.num_threads = numThreads.value_or(1);
        const std::string requestedProvider = provider.value_or("cpu");
        if (hotwordsFile.has_value() && !hotwordsFile->empty()) {
            config.hotwords_file = *hotwordsFile;
            config.decoding_method = "modified_beam_search";
            config.max_active_paths = std::max(4, config.max_active_paths);
        }
        if (hotwordsScore.has_value()) {
            config.hotwords_score = *hotwordsScore;
        }
        if (ruleFsts.has_value() && !ruleFsts->empty()) {
            config.rule_fsts = *ruleFsts;
        }
        if (ruleFars.has_value() && !ruleFars->empty()) {
            config.rule_fars = *ruleFars;
        }
        (void)dither;

        pImpl->qwen3_hotwords_csv.clear();
        if (detect.selectedKind == SttModelKind::kQwen3Asr && qwen3AsrOpts &&
            qwen3AsrOpts->hotwords.has_value() && !qwen3AsrOpts->hotwords->empty()) {
            pImpl->qwen3_hotwords_csv = NormalizeQwen3HotwordsCsv(*qwen3AsrOpts->hotwords);
        }

        try {
            const auto ladder = sherpa_onnx::RunProviderLadder(
                requestedProvider, "stt",
                [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
                    config.model_config.provider = step.engine_provider;
                    SHERPAONNX_INJECT_OOM("stt", kInit);
                    auto created = sherpa_onnx::cxx::OfflineRecognizer::Create(config);
                    if (created.Get() == nullptr) {
                        *error = "OfflineRecognizer::Create returned null";
                        return false;
                    }
                    pImpl->recognizer = std::move(created);
                    return true;
                },
                    sherpa_onnx::EngineTraits(sherpa_onnx::EngineKind::kSherpa,
                                              SherpaHasQnnPath(detect.selectedKind)));
            result.providerReport = ladder.ReportJson();
            if (!ladder.ok) {
                // Out of memory ends the attempt list and keeps its code.
                result.error = ladder.out_of_memory
                    ? std::string(kSttErrorOutOfMemory) +
                          ": Not enough memory to load the speech-to-text model: " + ladder.error
                    : ladder.error;
                LOGE("[SherpaOnnx:init] stt custom Create Get()==null branch=reject");
                return result;
            }
            pImpl->executionProvider = ladder.execution_provider;
            result.executionProvider = ladder.execution_provider;
            LOGI("[SherpaOnnx:init] stt custom Create Get() ok");
        } catch (const std::bad_alloc& e) {
            result.error = std::string(kSttErrorOutOfMemory) +
                           ": Not enough memory to load the speech-to-text model: " + e.what();
            return result;
        } catch (const std::exception& e) {
            result.error = IsOutOfMemory(e)
                ? std::string(kSttErrorOutOfMemory) +
                      ": Not enough memory to load the speech-to-text model: " + e.what()
                : std::string("STT_INIT_FAILED: ") + e.what();
            return result;
        }

        pImpl->lastConfig = config;
        pImpl->modelDir = "custom";
        pImpl->currentModelKind = detect.selectedKind;
        pImpl->initialized = true;

        result.success = true;
        result.detectedModels = detect.detectedModels;
        result.modelType = modelType;
        result.decodingMethod = config.decoding_method;
        return result;
    } catch (const std::exception& e) {
        result.error = std::string("Exception during custom initialization: ") + e.what();
        return result;
    }
}

namespace {
/** sherpa-onnx token times are float seconds; the SDK carries whole µs from here on. */
std::vector<int64_t> secondsToUs(const std::vector<float>& seconds) {
    std::vector<int64_t> out;
    out.reserve(seconds.size());
    for (float s : seconds) out.push_back(static_cast<int64_t>(std::llround(static_cast<double>(s) * 1e6)));
    return out;
}

SttRecognitionResult offlineResultToSttResult(const sherpa_onnx::cxx::OfflineRecognizerResult& r) {
    SttRecognitionResult out;
    out.text = r.text;
    out.tokens = r.tokens;
    out.timestampsUs = secondsToUs(r.timestamps);
    out.lang = r.lang;
    out.emotion = r.emotion;
    out.event = r.event;
    out.durationsUs = secondsToUs(r.durations);
    return out;
}
}  // namespace

SttRecognitionResult SttWrapper::transcribeFile(const std::string& filePath) {
    if (!pImpl->initialized || !HasLiveRecognizerHandle(pImpl->recognizer)) {
        LOGE("Not initialized. Call initialize() first.");
        throw std::runtime_error("STT not initialized. Call initialize() first.");
    }

    auto fileExists = [](const std::string& path) -> bool {
        std::error_code ec;
        return fs::exists(path, ec) && !ec;
    };

    LOGI("Transcribe: file=%s", filePath.c_str());
    if (!fileExists(filePath)) {
        LOGE("Audio file not found: %s", filePath.c_str());
        throw std::runtime_error(std::string("Audio file not found: ") + filePath);
    }

    sherpa_onnx::cxx::Wave wave;
    try {
        wave = sherpa_onnx::cxx::ReadWave(filePath);
    } catch (const std::exception& e) {
        LOGE("Transcribe: ReadWave failed: %s", e.what());
        throw;
    } catch (...) {
        LOGE("Transcribe: ReadWave failed (unknown exception)");
        throw std::runtime_error(std::string("Failed to read audio file: ") + filePath);
    }

    if (wave.samples.empty()) {
        LOGE("Audio file is empty or failed to read: %s", filePath.c_str());
        throw std::runtime_error(std::string("Audio file is empty or could not be read: ") + filePath);
    }

    // Ensure safe conversions: AcceptWaveform expects 32-bit ints
    if (wave.samples.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        LOGE("Audio too large: sample count %zu exceeds int32_t max", wave.samples.size());
        throw std::runtime_error("Audio too large to process");
    }

    if (wave.sample_rate <= 0) {
        LOGE("Sample rate invalid: %d", wave.sample_rate);
        throw std::runtime_error("Unsupported sample rate");
    }
    const int32_t sample_rate = wave.sample_rate;

    int32_t n_samples = static_cast<int32_t>(wave.samples.size());

    try {
        // The engine run: under a provider other than cpu a failure is STT_PROVIDER_FAILED.
        return sherpa_onnx::RunEngine("STT", pImpl->executionProvider, [&] {
            SHERPAONNX_INJECT_OOM("stt", kRun);
            auto stream = pImpl->recognizer.value().CreateStream();
            if (pImpl->currentModelKind == SttModelKind::kQwen3Asr && !pImpl->qwen3_hotwords_csv.empty())
                stream.SetOption("hotwords", pImpl->qwen3_hotwords_csv.c_str());
            stream.AcceptWaveform(sample_rate, wave.samples.data(), n_samples);
            pImpl->recognizer.value().Decode(&stream);
            auto result = pImpl->recognizer.value().GetResult(&stream);
            return offlineResultToSttResult(result);
        });
    } catch (const std::exception& e) {
        LOGE("Transcribe: recognition failed: %s", e.what());
        throw;
    } catch (...) {
        LOGE("Transcribe: recognition failed (unknown exception)");
        throw std::runtime_error(
            "Recognition failed. Ensure the model supports offline decoding and audio is 16 kHz mono WAV."
        );
    }
}

SttRecognitionResult SttWrapper::transcribeSamples(const float* samples, int32_t numSamples,
                                                     int32_t sampleRate) {
    if (!pImpl->initialized || !HasLiveRecognizerHandle(pImpl->recognizer)) {
        LOGE("Not initialized. Call initialize() first.");
        throw std::runtime_error("STT not initialized. Call initialize() first.");
    }
    if (samples == nullptr || numSamples <= 0) {
        SttRecognitionResult empty;
        return empty;
    }
    try {
        return sherpa_onnx::RunEngine("STT", pImpl->executionProvider, [&] {
            SHERPAONNX_INJECT_OOM("stt", kRun);
            auto stream = pImpl->recognizer.value().CreateStream();
            if (pImpl->currentModelKind == SttModelKind::kQwen3Asr && !pImpl->qwen3_hotwords_csv.empty())
                stream.SetOption("hotwords", pImpl->qwen3_hotwords_csv.c_str());
            stream.AcceptWaveform(sampleRate, samples, numSamples);
            pImpl->recognizer.value().Decode(&stream);
            auto result = pImpl->recognizer.value().GetResult(&stream);
            return offlineResultToSttResult(result);
        });
    } catch (const std::exception& e) {
        LOGE("TranscribeSamples: recognition failed: %s", e.what());
        throw;
    } catch (...) {
        LOGE("TranscribeSamples: recognition failed (unknown exception)");
        throw std::runtime_error("Recognition failed.");
    }
}

SttRecognitionResult SttWrapper::transcribeSamples(const std::vector<float>& samples, int32_t sampleRate) {
    if (samples.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        LOGE("Samples too large: %zu", samples.size());
        throw std::runtime_error("Samples array too large to process");
    }
    return transcribeSamples(samples.empty() ? nullptr : samples.data(),
                             static_cast<int32_t>(samples.size()), sampleRate);
}

SttRecognitionResult SttWrapper::transcribeSamplesChunked(const std::vector<float>& samples, int32_t sampleRate, int32_t chunkSize) {
    if (!pImpl->initialized || !HasLiveRecognizerHandle(pImpl->recognizer)) {
        LOGE("Not initialized. Call initialize() first.");
        throw std::runtime_error("STT not initialized. Call initialize() first.");
    }
    if (samples.empty()) {
        SttRecognitionResult empty;
        return empty;
    }
    const int32_t n = static_cast<int32_t>(samples.size());
    const int32_t cs = std::max(1, chunkSize);
    try {
        return sherpa_onnx::RunEngine("STT", pImpl->executionProvider, [&] {
            SHERPAONNX_INJECT_OOM("stt", kRun);
            auto stream = pImpl->recognizer.value().CreateStream();
            if (pImpl->currentModelKind == SttModelKind::kQwen3Asr && !pImpl->qwen3_hotwords_csv.empty())
                stream.SetOption("hotwords", pImpl->qwen3_hotwords_csv.c_str());
            if (n <= cs) {
                stream.AcceptWaveform(sampleRate, samples.data(), n);
            } else {
                // Long segment: feed in chunkSize batches. Whisper uses a 30-second internal window.
                int32_t offset = 0;
                while (offset < n) {
                    int32_t count = std::min(cs, n - offset);
                    stream.AcceptWaveform(sampleRate, samples.data() + offset, count);
                    offset += count;
                }
            }
            pImpl->recognizer.value().Decode(&stream);
            auto result = pImpl->recognizer.value().GetResult(&stream);
            return offlineResultToSttResult(result);
        });
    } catch (const std::exception& e) {
        LOGE("TranscribeSamplesChunked: recognition failed: %s", e.what());
        throw;
    } catch (...) {
        LOGE("TranscribeSamplesChunked: recognition failed (unknown exception)");
        throw std::runtime_error("Recognition failed.");
    }
}

void SttWrapper::setConfig(const SttRuntimeConfigOptions& options) {
    if (!pImpl->initialized || !HasLiveRecognizerHandle(pImpl->recognizer) || !pImpl->lastConfig.has_value()) {
        LOGE("Not initialized or no stored config.");
        throw std::runtime_error("STT not initialized. Call initialize() first.");
    }
    auto& config = pImpl->lastConfig.value();
    if (options.hotwords_file.has_value() && !options.hotwords_file->empty()) {
        if (!SupportsHotwords(pImpl->currentModelKind)) {
            LOGE("Hotwords are only supported for transducer models.");
            throw std::runtime_error("STT_HOTWORDS_UNSUPPORTED: Hotwords are only supported for transducer models (transducer, nemo_transducer). Current model type is not transducer.");
        }
        auto validateErr = ValidateHotwordsFile(*options.hotwords_file);
        if (validateErr.has_value()) {
            LOGE("%s", validateErr->c_str());
            throw std::runtime_error("STT_HOTWORDS_FILE_INVALID: " + *validateErr);
        }
    }
    if (options.decoding_method.has_value()) config.decoding_method = *options.decoding_method;
    if (options.max_active_paths.has_value()) config.max_active_paths = *options.max_active_paths;
    if (options.hotwords_file.has_value()) config.hotwords_file = *options.hotwords_file;
    if (options.hotwords_score.has_value()) config.hotwords_score = *options.hotwords_score;
    if (options.blank_penalty.has_value()) config.blank_penalty = *options.blank_penalty;
    if (options.rule_fsts.has_value()) config.rule_fsts = *options.rule_fsts;
    if (options.rule_fars.has_value()) config.rule_fars = *options.rule_fars;
    if (!config.hotwords_file.empty()) {
        config.decoding_method = "modified_beam_search";
        config.max_active_paths = std::max(4, config.max_active_paths);
    }
    pImpl->recognizer.value().SetConfig(config);
}

bool SttWrapper::isInitialized() const {
    return pImpl->initialized;
}

void SttWrapper::release() {
    if (pImpl->initialized) {
        pImpl->recognizer.reset();
        pImpl->lastConfig.reset();
        pImpl->qwen3_hotwords_csv.clear();
        pImpl->initialized = false;
        pImpl->modelDir.clear();
        pImpl->currentModelKind = sherpaonnx::SttModelKind::kUnknown;
    }
}

} // namespace sherpaonnx
