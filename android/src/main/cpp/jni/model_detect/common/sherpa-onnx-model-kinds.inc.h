/**
 * sherpa-onnx-model-kinds.inc.h
 *
 * The one table of every model kind. Each model-kind enum, its canonical string (the public
 * `modelType` literal), its display name (for error prose) and its parse aliases are written
 * once here; the enum, `<Enum>ToString`, `<Enum>DisplayName` and `Parse<X>ModelType` are
 * generated from the rows. Platform bridges (Kotlin, ObjC++) never keep their own copies: they
 * take the strings the native detect / init entry points already return.
 *
 * Rows
 *   SO_<X>_KINDS(X, E)   X(E, enumerator, "canonical", "Display Name")   in enum order
 *   SO_<X>_ALIASES(X, E) X(E, "alias", enumerator)                       extra accepted inputs
 *
 * Parse rule (the same for every enum): trim ASCII whitespace, ASCII case-insensitive, canonical
 * strings first, then aliases. Unrecognized, empty and "auto" input gives kUnknown. Canonical
 * strings and aliases are written lower-case. The "auto" sentinel is read the same way
 * (`IsAutoModelType`: empty, or "auto" trimmed and in any case).
 *
 * The TypeScript `*_MODEL_TYPES` lists of the public API are guarded against these rows by
 * src/__tests__/modelKindMacroGuard.test.ts.
 */
#ifndef SHERPA_ONNX_MODEL_KINDS_INC_H
#define SHERPA_ONNX_MODEL_KINDS_INC_H

#include <initializer_list>
#include <string>
#include <string_view>

namespace sherpaonnx {
namespace model_kinds {

/** Trims ASCII whitespace and lower-cases ASCII letters. */
inline std::string NormalizeKindString(std::string_view s) {
    size_t b = 0;
    size_t e = s.size();
    auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
    while (b < e && isSpace(s[b])) ++b;
    while (e > b && isSpace(s[e - 1])) --e;
    std::string out(s.substr(b, e - b));
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

/** True for the "auto" sentinel of a `modelType` input: empty, or "auto" in any case, trimmed. */
inline bool IsAutoModelType(std::string_view s) {
    const std::string t = NormalizeKindString(s);
    return t.empty() || t == "auto";
}

/** The accepted values in prose: "a", "a or b", "a, b or c". */
inline std::string JoinChoices(std::initializer_list<const char*> items) {
    std::string out;
    size_t i = 0;
    for (const char* item : items) {
        if (i > 0) out += (i + 1 == items.size()) ? " or " : ", ";
        out += item;
        ++i;
    }
    return out;
}

/** "auto" for the sentinel, else the input unchanged: one place that reads the sentinel. */
inline std::string AutoOrModelType(std::string_view s) {
    return IsAutoModelType(s) ? std::string("auto") : std::string(s);
}

}  // namespace model_kinds
}  // namespace sherpaonnx

// ---- Speech recognition (offline) -------------------------------------------------------------
#define SO_STT_KINDS(X, E) \
    X(E, kTransducer, "transducer", "Transducer") \
    X(E, kNemoTransducer, "nemo_transducer", "NeMo Transducer") \
    X(E, kParaformer, "paraformer", "Paraformer") \
    X(E, kNemoCtc, "nemo_ctc", "NeMo CTC") \
    X(E, kWenetCtc, "wenet_ctc", "WeNet CTC") \
    X(E, kSenseVoice, "sense_voice", "SenseVoice") \
    X(E, kZipformerCtc, "zipformer_ctc", "Zipformer CTC") \
    X(E, kWhisper, "whisper", "Whisper") \
    X(E, kFunAsrNano, "funasr_nano", "FunASR Nano") \
    X(E, kQwen3Asr, "qwen3_asr", "Qwen3 ASR") \
    X(E, kCohereTranscribe, "cohere_transcribe", "Cohere Transcribe") \
    X(E, kFireRedAsr, "fire_red_asr", "Fire Red ASR") \
    X(E, kMoonshine, "moonshine", "Moonshine") \
    X(E, kMoonshineV2, "moonshine_v2", "Moonshine v2") \
    X(E, kDolphin, "dolphin", "Dolphin") \
    X(E, kCanary, "canary", "Canary") \
    X(E, kOmnilingual, "omnilingual", "Omnilingual") \
    X(E, kMedAsr, "medasr", "MedASR") \
    X(E, kTeleSpeechCtc, "telespeech_ctc", "TeleSpeech CTC") \
    X(E, kToneCtc, "tone_ctc", "Tone CTC")
#define SO_STT_ALIASES(X, E) \
    X(E, "ctc", kZipformerCtc)

// ---- Speech recognition (streaming; zipformer2 CTC is its own kind, not the offline one) -------
#define SO_ONLINE_STT_KINDS(X, E) \
    X(E, kTransducer, "transducer", "Transducer") \
    X(E, kNemoTransducer, "nemo_transducer", "NeMo Transducer") \
    X(E, kParaformer, "paraformer", "Paraformer") \
    X(E, kZipformer2Ctc, "zipformer2_ctc", "Zipformer2 CTC") \
    X(E, kNemoCtc, "nemo_ctc", "NeMo CTC") \
    X(E, kToneCtc, "tone_ctc", "Tone CTC")
#define SO_ONLINE_STT_ALIASES(X, E) \
    X(E, "zipformer_ctc", kZipformer2Ctc) \
    X(E, "ctc", kZipformer2Ctc)

// ---- Text to speech ---------------------------------------------------------------------------
#define SO_TTS_KINDS(X, E) \
    X(E, kVits, "vits", "VITS") \
    X(E, kMatcha, "matcha", "Matcha") \
    X(E, kKokoro, "kokoro", "Kokoro") \
    X(E, kKitten, "kitten", "Kitten") \
    X(E, kPocket, "pocket", "Pocket") \
    X(E, kZipvoice, "zipvoice", "Zipvoice") \
    X(E, kSupertonic, "supertonic", "Supertonic")
#define SO_TTS_ALIASES(X, E)

// ---- Speech enhancement -----------------------------------------------------------------------
#define SO_ENHANCEMENT_KINDS(X, E) \
    X(E, kGtcrn, "gtcrn", "GTCRN") \
    X(E, kDpdfNet, "dpdfnet", "DPDFNet") \
    X(E, kVoxLock, "voxlock", "VoxLock")
#define SO_ENHANCEMENT_ALIASES(X, E)

// ---- Punctuation: offline = CT-Transformer; online = CNN-BiLSTM (+ bpe.vocab) -------------------
#define SO_PUNCTUATION_KINDS(X, E) \
    X(E, kCtTransformer, "ct_transformer", "CT-Transformer (offline)") \
    X(E, kCnnBilstm, "cnn_bilstm", "CNN-BiLSTM (online)")
#define SO_PUNCTUATION_ALIASES(X, E)

// ---- Voice activity detection -----------------------------------------------------------------
#define SO_VAD_KINDS(X, E) \
    X(E, kSileroVad, "silero_vad", "Silero VAD") \
    X(E, kTenVad, "ten_vad", "TEN VAD")
#define SO_VAD_ALIASES(X, E)

// ---- Forced alignment -------------------------------------------------------------------------
#define SO_ALIGNMENT_KINDS(X, E) \
    X(E, kWav2Vec2, "wav2vec2", "wav2vec2")
#define SO_ALIGNMENT_ALIASES(X, E)

// ---- Offline OCR families ---------------------------------------------------------------------
// kPpocr; kDoctr = docTR / OnnxTR det+rec packs (ocr_manifest.json); kDocVlm = Granite-Docling
// packs (vision encoder, embed tokens, merged decoder, tokenizer, manifest); kNemotronParse =
// granite octet plus patch_embed + pos_embed.npy; kPaddleocrVl = vision_encoder + embedding +
// decoder (not embed_tokens / decoder_model_merged). Bare "paddleocr" means ppocr, never the VLM.
#define SO_OCR_KINDS(X, E) \
    X(E, kPpocr, "ppocr", "ppocr") \
    X(E, kDoctr, "doctr", "doctr") \
    X(E, kDocVlm, "doc_vlm", "doc_vlm") \
    X(E, kNemotronParse, "nemotron_parse", "nemotron_parse") \
    X(E, kPaddleocrVl, "paddleocr_vl", "paddleocr_vl")
#define SO_OCR_ALIASES(X, E) \
    X(E, "paddleocr-vl", kPaddleocrVl) \
    X(E, "paddleocr", kPpocr) \
    X(E, "pp-ocr", kPpocr) \
    X(E, "nemotron-parse", kNemotronParse) \
    X(E, "docvlm", kDocVlm) \
    X(E, "doc-vlm", kDocVlm) \
    X(E, "granite-docling", kDocVlm) \
    X(E, "docling", kDocVlm) \
    X(E, "onnxtr", kDoctr) \
    X(E, "doc-tr", kDoctr) \
    X(E, "doc_tr", kDoctr)

// ---- Source separation ------------------------------------------------------------------------
#define SO_SEPARATION_KINDS(X, E) \
    X(E, kSpleeter, "spleeter", "Spleeter") \
    X(E, kUvr, "uvr", "UVR")
#define SO_SEPARATION_ALIASES(X, E)

// ---- Speaker embedding (WeSpeaker / 3D-Speaker / NeMo) ---------------------------------------
#define SO_SPEAKER_EMBEDDING_KINDS(X, E) \
    X(E, kWespeaker, "wespeaker", "wespeaker") \
    X(E, k3dSpeaker, "3d-speaker", "3d-speaker") \
    X(E, kNemo, "nemo", "nemo")
#define SO_SPEAKER_EMBEDDING_ALIASES(X, E) \
    X(E, "3dspeaker", k3dSpeaker) \
    X(E, "3d_speaker", k3dSpeaker)

// ---- Speaker diarization (pyannote / ReVerb offline; sortformer streaming) --------------------
#define SO_DIARIZATION_KINDS(X, E) \
    X(E, kPyannote, "pyannote", "pyannote") \
    X(E, kReverb, "reverb", "reverb") \
    X(E, kSortformer, "sortformer", "sortformer")
#define SO_DIARIZATION_ALIASES(X, E)

// ---- Spoken language identification (Whisper multilingual) ------------------------------------
#define SO_LANGUAGE_ID_KINDS(X, E) \
    X(E, kWhisper, "whisper", "whisper")
#define SO_LANGUAGE_ID_ALIASES(X, E)

// ---- Keyword spotting (online Zipformer2 transducer) ------------------------------------------
#define SO_KWS_KINDS(X, E) \
    X(E, kTransducer, "transducer", "transducer")
#define SO_KWS_ALIASES(X, E)

// ---- Offline audio tagging (zipformer or CED) -------------------------------------------------
#define SO_AUDIO_TAGGING_KINDS(X, E) \
    X(E, kZipformer, "zipformer", "zipformer") \
    X(E, kCed, "ced", "ced")
#define SO_AUDIO_TAGGING_ALIASES(X, E)

// ---- Generators -------------------------------------------------------------------------------
#define SO_KIND_ENUM_ROW_(E, e, str, disp) e,
#define SO_KIND_TOSTRING_ROW_(E, e, str, disp) case E::e: return str;
#define SO_KIND_DISPLAY_ROW_(E, e, str, disp) case E::e: return disp;
#define SO_KIND_PARSE_ROW_(E, e, str, disp) if (t == str) return E::e;
#define SO_KIND_ALIAS_ROW_(E, alias, e) if (t == alias) return E::e;
#define SO_KIND_CHOICE_ROW_(E, e, str, disp) str,

/** Declares `enum class Enum { kUnknown, <rows> }`. */
#define SO_DECLARE_KIND_ENUM(Enum, KINDS) \
    enum class Enum { kUnknown, KINDS(SO_KIND_ENUM_ROW_, Enum) };

/**
 * Defines inline `const char* ToStringFn(Enum)` ("unknown" for kUnknown), `const char*
 * DisplayFn(Enum)` ("Unknown" for kUnknown) and `Enum ParseFn(std::string_view)`.
 */
#define SO_DEFINE_KIND_FUNCS(Enum, ToStringFn, DisplayFn, ParseFn, KINDS, ALIASES) \
    inline const char* ToStringFn(Enum k) { \
        switch (k) { \
            KINDS(SO_KIND_TOSTRING_ROW_, Enum) \
            default: return "unknown"; \
        } \
    } \
    inline const char* DisplayFn(Enum k) { \
        switch (k) { \
            KINDS(SO_KIND_DISPLAY_ROW_, Enum) \
            default: return "Unknown"; \
        } \
    } \
    inline Enum ParseFn(std::string_view modelType) { \
        const std::string t = ::sherpaonnx::model_kinds::NormalizeKindString(modelType); \
        if (t.empty()) return Enum::kUnknown; \
        KINDS(SO_KIND_PARSE_ROW_, Enum) \
        ALIASES(SO_KIND_ALIAS_ROW_, Enum) \
        return Enum::kUnknown; \
    }

/** Defines inline `std::string ChoicesFn()`: the canonical strings in prose ("a or b"), for messages. */
#define SO_DEFINE_KIND_CHOICES(ChoicesFn, KINDS) \
    inline std::string ChoicesFn() { \
        return ::sherpaonnx::model_kinds::JoinChoices({KINDS(SO_KIND_CHOICE_ROW_, _)}); \
    }

/**
 * Enum plus its functions in one go; names follow `<Enum>ToString`, `<Enum>DisplayName`,
 * `Parse<Stem>ModelType` and `<Enum>Choices`.
 */
#define SO_DEFINE_MODEL_KIND(Enum, Stem, TABLE) \
    SO_DECLARE_KIND_ENUM(Enum, SO_##TABLE##_KINDS) \
    SO_DEFINE_KIND_FUNCS(Enum, Enum##ToString, Enum##DisplayName, Parse##Stem##ModelType, \
                         SO_##TABLE##_KINDS, SO_##TABLE##_ALIASES) \
    SO_DEFINE_KIND_CHOICES(Enum##Choices, SO_##TABLE##_KINDS)

#endif  // SHERPA_ONNX_MODEL_KINDS_INC_H
