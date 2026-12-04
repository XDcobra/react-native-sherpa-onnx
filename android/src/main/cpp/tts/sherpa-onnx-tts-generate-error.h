/**
 * sherpa-onnx-tts-generate-error.h
 *
 * Why a TTS generate call gave no audio, as a stable code plus a readable
 * message. Shared by the Android JNI and iOS bridges so both reject with the
 * same code.
 */

#ifndef SHERPA_ONNX_TTS_GENERATE_ERROR_H
#define SHERPA_ONNX_TTS_GENERATE_ERROR_H

#include "sherpa-onnx-model-detect.h"
#include "../ort/NativeRunGuard.h"

#include <exception>
#include <new>
#include <string>

namespace sherpaonnx {

/** Generation ran out of memory (std::bad_alloc or an ONNX Runtime allocation failure). */
inline constexpr const char* kTtsErrorOom = "TTS_OUT_OF_MEMORY";
/** Generation threw, or the engine was not ready. */
inline constexpr const char* kTtsErrorGenerate = "TTS_GENERATE_FAILED";
/** The engine handle is gone or was never created (same code as the Kotlin/TS `TTS_NOT_INITIALIZED`). */
inline constexpr const char* kTtsErrorNotInitialized = "TTS_NOT_INITIALIZED";
/** The model ran without an error but returned no audio for non-empty input. */
inline constexpr const char* kTtsErrorEmptyOutput = "TTS_EMPTY_OUTPUT";
inline constexpr const char* kTtsErrorLexiconMissing = "TTS_LEXICON_MISSING";

struct TtsGenerateError {
    std::string code;
    std::string message;
};

inline TtsGenerateError TtsErrorFromException(const std::exception& e) {
    const std::string what = e.what() != nullptr ? e.what() : "";
    if (IsOutOfMemory(e)) {
        return {kTtsErrorOom, "Not enough memory for text-to-speech: " + what};
    }
    return {kTtsErrorGenerate, "TTS generation failed: " + what};
}

inline TtsGenerateError TtsErrorFromUnknownException() {
    return {kTtsErrorGenerate, "TTS generation failed with an unknown native error"};
}

inline TtsGenerateError TtsErrorNotInitialized() {
    return {kTtsErrorNotInitialized, "TTS not initialized. Call initialize() first."};
}

inline TtsGenerateError TtsErrorEmptyText() {
    return {kTtsErrorGenerate, "TTS input text is empty"};
}

/**
 * Plain text was given to an engine that cannot turn it into tokens (no lexicon is
 * loaded), so upstream would drop every word. Nothing is synthesized.
 */
inline TtsGenerateError TtsErrorLexiconMissing() {
    return {kTtsErrorLexiconMissing,
            "No lexicon is loaded, so the words of the text cannot be turned into tokens. "
            "Pass a lexicon at init (option lexicon), or synthesize with tokens or "
            "phonemeCodepoints."};
}

/**
 * The model returned no audio although the input was not empty. Upstream drops
 * such text without an error, so the cause cannot be told for sure; the message
 * names the usual ones per model.
 */
inline TtsGenerateError TtsErrorForEmptyOutput(TtsModelKind kind) {
    switch (kind) {
        case TtsModelKind::kZipvoice:
            return {kTtsErrorEmptyOutput,
                    "ZipVoice produced no audio for this text. ZipVoice skips every word that "
                    "is missing from its loaded lexicons without an error, so English text needs "
                    "an English lexicon (e.g. lexicon-en-us.txt) loaded next to the Chinese one "
                    "(init option lexicon). The "
                    "text may also be too short for the reference audio and speed."};
        case TtsModelKind::kPocket:
            return {kTtsErrorEmptyOutput,
                    "Pocket TTS produced no audio for this text. Check that the text has words "
                    "the model can read and that the reference audio holds speech."};
        default:
            return {kTtsErrorEmptyOutput,
                    "The TTS model produced no audio for this text. Check that the text has "
                    "words the model can read."};
    }
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_TTS_GENERATE_ERROR_H
