/**
 * sherpa-onnx-validate-stt.cpp
 *
 * Validates that all required file paths are set for a given SttModelKind.
 * Requirements are declared in static tables at the top of this file —
 * edit them when adding a new model type or changing what is required.
 */
#include "sherpa-onnx-validate-stt.h"
#include "sherpa-onnx-stt-qnn.h"
#include <cstddef>
#include <cstring>

namespace sherpaonnx {
namespace {

// ============================================================
// REQUIREMENT TABLES — one entry per SttModelKind (or group).
// Edit here when adding a new model type or changing requirements.
// ============================================================

static const SttFieldRequirement kTransducerReqs[] = {
    {"encoder",  &SttModelPaths::encoder,  true},
    {"decoder",  &SttModelPaths::decoder,  true},
    {"joiner",   &SttModelPaths::joiner,   true},
    {"tokens",   &SttModelPaths::tokens,   true},
    {"bpeVocab", &SttModelPaths::bpeVocab, false},
};

// Offline paraformer catalog: single model.onnx via paraformerModel (+ tokens).
// Detect may also accept streaming encoder+decoder via acceptStreamingParaformerLayout.
// Streaming custom-init catalog: GetOnlineSttPathRequirements.
static const SttFieldRequirement kParaformerReqs[] = {
    {"paraformerModel", &SttModelPaths::paraformerModel, true},
    {"tokens",          &SttModelPaths::tokens,          true},
};

static const SttFieldRequirement kCtcReqs[] = {
    {"ctcModel", &SttModelPaths::ctcModel, true},
    {"tokens",   &SttModelPaths::tokens,   true},
};

static const SttFieldRequirement kWhisperReqs[] = {
    {"whisperEncoder", &SttModelPaths::whisperEncoder, true},
    {"whisperDecoder", &SttModelPaths::whisperDecoder, true},
    {"tokens",         &SttModelPaths::tokens,         true},
};

static const SttFieldRequirement kFunAsrNanoReqs[] = {
    {"funasrEncoderAdaptor", &SttModelPaths::funasrEncoderAdaptor, true},
    {"funasrLlm",            &SttModelPaths::funasrLlm,            true},
    {"funasrEmbedding",      &SttModelPaths::funasrEmbedding,      true},
    {"funasrTokenizer",      &SttModelPaths::funasrTokenizer,      true},
};

static const SttFieldRequirement kQwen3AsrReqs[] = {
    {"qwen3ConvFrontend", &SttModelPaths::qwen3ConvFrontend, true},
    {"qwen3Encoder",      &SttModelPaths::qwen3Encoder,      true},
    {"qwen3Decoder",      &SttModelPaths::qwen3Decoder,      true},
    {"qwen3Tokenizer",    &SttModelPaths::qwen3Tokenizer,    true},
};

static const SttFieldRequirement kCohereTranscribeReqs[] = {
    {"cohereEncoder", &SttModelPaths::cohereEncoder, true},
    {"cohereDecoder", &SttModelPaths::cohereDecoder, true},
    {"tokens",        &SttModelPaths::tokens,        true},
};

static const SttFieldRequirement kMoonshineReqs[] = {
    {"moonshinePreprocessor",    &SttModelPaths::moonshinePreprocessor,    true},
    {"moonshineEncoder",         &SttModelPaths::moonshineEncoder,         true},
    {"moonshineUncachedDecoder", &SttModelPaths::moonshineUncachedDecoder, true},
    {"moonshineCachedDecoder",   &SttModelPaths::moonshineCachedDecoder,   true},
    {"tokens",                   &SttModelPaths::tokens,                   true},
};

static const SttFieldRequirement kMoonshineV2Reqs[] = {
    {"moonshineEncoder",       &SttModelPaths::moonshineEncoder,       true},
    {"moonshineMergedDecoder", &SttModelPaths::moonshineMergedDecoder, true},
    {"tokens",                 &SttModelPaths::tokens,                 true},
};

static const SttFieldRequirement kFireRedReqs[] = {
    {"fireRedEncoder", &SttModelPaths::fireRedEncoder, true},
    {"fireRedDecoder", &SttModelPaths::fireRedDecoder, true},
    {"tokens",         &SttModelPaths::tokens,         true},
};

static const SttFieldRequirement kCanaryReqs[] = {
    {"canaryEncoder", &SttModelPaths::canaryEncoder, true},
    {"canaryDecoder", &SttModelPaths::canaryDecoder, true},
    {"tokens",        &SttModelPaths::tokens,        true},
};

static const SttFieldRequirement kDolphinReqs[] = {
    {"dolphinModel", &SttModelPaths::dolphinModel, true},
    {"tokens",       &SttModelPaths::tokens,       true},
};

static const SttFieldRequirement kOmnilingualReqs[] = {
    {"omnilingualModel", &SttModelPaths::omnilingualModel, true},
    {"tokens",           &SttModelPaths::tokens,           true},
};

static const SttFieldRequirement kMedAsrReqs[] = {
    {"medasrModel", &SttModelPaths::medasrModel, true},
    {"tokens",      &SttModelPaths::tokens,      true},
};

static const SttFieldRequirement kTeleSpeechReqs[] = {
    {"telespeechCtcModel", &SttModelPaths::telespeechCtcModel, true},
    {"tokens",             &SttModelPaths::tokens,             true},
};

// ============================================================

static const SttFieldRequirement* GetRequirements(SttModelKind kind, size_t& count) {
    switch (kind) {
        case SttModelKind::kTransducer:
        case SttModelKind::kNemoTransducer:
            count = std::size(kTransducerReqs);
            return kTransducerReqs;
        case SttModelKind::kParaformer:
            count = std::size(kParaformerReqs);
            return kParaformerReqs;
        case SttModelKind::kNemoCtc:
        case SttModelKind::kWenetCtc:
        case SttModelKind::kSenseVoice:
        case SttModelKind::kZipformerCtc:
        case SttModelKind::kToneCtc:
            count = std::size(kCtcReqs);
            return kCtcReqs;
        case SttModelKind::kWhisper:
            count = std::size(kWhisperReqs);
            return kWhisperReqs;
        case SttModelKind::kFunAsrNano:
            count = std::size(kFunAsrNanoReqs);
            return kFunAsrNanoReqs;
        case SttModelKind::kQwen3Asr:
            count = std::size(kQwen3AsrReqs);
            return kQwen3AsrReqs;
        case SttModelKind::kCohereTranscribe:
            count = std::size(kCohereTranscribeReqs);
            return kCohereTranscribeReqs;
        case SttModelKind::kMoonshine:
            count = std::size(kMoonshineReqs);
            return kMoonshineReqs;
        case SttModelKind::kMoonshineV2:
            count = std::size(kMoonshineV2Reqs);
            return kMoonshineV2Reqs;
        case SttModelKind::kFireRedAsr:
            count = std::size(kFireRedReqs);
            return kFireRedReqs;
        case SttModelKind::kCanary:
            count = std::size(kCanaryReqs);
            return kCanaryReqs;
        case SttModelKind::kDolphin:
            count = std::size(kDolphinReqs);
            return kDolphinReqs;
        case SttModelKind::kOmnilingual:
            count = std::size(kOmnilingualReqs);
            return kOmnilingualReqs;
        case SttModelKind::kMedAsr:
            count = std::size(kMedAsrReqs);
            return kMedAsrReqs;
        case SttModelKind::kTeleSpeechCtc:
            count = std::size(kTeleSpeechReqs);
            return kTeleSpeechReqs;
        default:
            count = 0;
            return nullptr;
    }
}

static const char* SttKindToName(SttModelKind k) {
    switch (k) {
        case SttModelKind::kTransducer:    return "Transducer";
        case SttModelKind::kNemoTransducer: return "NeMo Transducer";
        case SttModelKind::kParaformer:    return "Paraformer";
        case SttModelKind::kNemoCtc:       return "NeMo CTC";
        case SttModelKind::kWenetCtc:      return "WeNet CTC";
        case SttModelKind::kSenseVoice:    return "SenseVoice";
        case SttModelKind::kZipformerCtc:  return "Zipformer CTC";
        case SttModelKind::kWhisper:       return "Whisper";
        case SttModelKind::kFunAsrNano:    return "FunASR Nano";
        case SttModelKind::kQwen3Asr:      return "Qwen3 ASR";
        case SttModelKind::kCohereTranscribe: return "Cohere Transcribe";
        case SttModelKind::kFireRedAsr:    return "Fire Red ASR";
        case SttModelKind::kMoonshine:     return "Moonshine";
        case SttModelKind::kMoonshineV2:   return "Moonshine v2";
        case SttModelKind::kDolphin:       return "Dolphin";
        case SttModelKind::kCanary:        return "Canary";
        case SttModelKind::kOmnilingual:   return "Omnilingual";
        case SttModelKind::kMedAsr:        return "MedASR";
        case SttModelKind::kTeleSpeechCtc: return "TeleSpeech CTC";
        case SttModelKind::kToneCtc:       return "Tone CTC";
        default:                           return "Unknown";
    }
}

static const char* GetFieldHint(const char* fieldName) {
    if (std::strcmp(fieldName, "tokens") == 0)
        return "Ensure tokens.txt is present in the model directory.";
    return nullptr;
}

} // namespace

static void AppendMissingError(
    SttValidationResult& result,
    SttModelKind kind,
    const std::string& modelDir
) {
    if (result.missingRequired.empty()) return;
    result.ok = false;
    result.error = std::string("STT ") + SttKindToName(kind)
                 + ": missing required files in " + modelDir + ": ";
    for (size_t i = 0; i < result.missingRequired.size(); ++i) {
        if (i > 0) result.error += ", ";
        result.error += result.missingRequired[i];
        const char* hint = GetFieldHint(result.missingRequired[i].c_str());
        if (hint) {
            result.error += " (";
            result.error += hint;
            result.error += ")";
        }
    }
}

SttValidationResult ValidateSttPaths(
    SttModelKind kind,
    const SttModelPaths& paths,
    const std::string& modelDir,
    bool acceptStreamingParaformerLayout
) {
    SttValidationResult result;

    // A QNN set (any qnn* key) replaces the kind's ONNX model files: its roles plus tokens.
    if (!paths.qnn.Empty()) {
        std::vector<std::string> onnxKeysSet;
        size_t count = 0;
        const auto* reqs = GetRequirements(kind, count);
        for (size_t i = 0; reqs != nullptr && i < count; ++i) {
            const std::string name = reqs[i].fieldName;
            if (name == "tokens" || name == "bpeVocab") continue;
            if (!(paths.*(reqs[i].field)).empty()) onnxKeysSet.push_back(name);
        }
        const std::string error = CheckSttQnnSet(
            std::string("STT ") + SttKindToName(kind), SttQnnRoles(kind), paths.qnn, onnxKeysSet,
            !paths.tokens.empty(), &result.missingRequired);
        if (!error.empty()) {
            result.ok = false;
            result.error = error + " (" + modelDir + ")";
        }
        return result;
    }

    // Detect-only: streaming paraformer uses encoder+decoder (no single model.onnx).
    // Offline custom init / GetSttPathRequirements stay paraformerModel-only.
    if (kind == SttModelKind::kParaformer && acceptStreamingParaformerLayout) {
        const bool offlineOk = !paths.paraformerModel.empty() && !paths.tokens.empty();
        const bool streamingOk =
            !paths.encoder.empty() && !paths.decoder.empty() && !paths.tokens.empty();
        if (offlineOk || streamingOk) {
            return result;
        }
        if (paths.tokens.empty()) {
            result.missingRequired.push_back("tokens");
        }
        if (paths.paraformerModel.empty() &&
            (paths.encoder.empty() || paths.decoder.empty())) {
            result.missingRequired.push_back("paraformerModel");
            if (paths.encoder.empty()) result.missingRequired.push_back("encoder");
            if (paths.decoder.empty()) result.missingRequired.push_back("decoder");
        } else if (paths.paraformerModel.empty()) {
            if (paths.encoder.empty()) result.missingRequired.push_back("encoder");
            if (paths.decoder.empty()) result.missingRequired.push_back("decoder");
        }
        AppendMissingError(result, kind, modelDir);
        return result;
    }

    size_t count = 0;
    const auto* reqs = GetRequirements(kind, count);
    if (!reqs) return result;

    for (size_t i = 0; i < count; ++i) {
        if (reqs[i].required && (paths.*(reqs[i].field)).empty()) {
            result.missingRequired.push_back(reqs[i].fieldName);
        }
    }

    AppendMissingError(result, kind, modelDir);
    return result;
}

std::vector<CustomPathFieldSpec> GetSttPathRequirements(SttModelKind kind) {
    std::vector<CustomPathFieldSpec> specs;
    size_t count = 0;
    const auto* reqs = GetRequirements(kind, count);
    if (!reqs) return specs;
    specs.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        specs.push_back({reqs[i].fieldName, reqs[i].required});
    }
    // The QNN alternative: optional keys; when one is set, the QNN set replaces the ONNX files.
    for (SttQnnRole r : SttQnnRoles(kind)) {
        specs.push_back({SttQnnRoleKey(r), false});
    }
    return specs;
}

} // namespace sherpaonnx
