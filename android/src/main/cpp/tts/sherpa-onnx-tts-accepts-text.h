/**
 * sherpa-onnx-tts-accepts-text.h
 *
 * Whether a TTS engine can turn plain text into tokens. Decided from what the SDK
 * already knows at init (no upstream symbol needed), following upstream's rule: with
 * a lexicon, text works; without one the caller must pass tokens or phonemes.
 *
 *   acceptsText = a lexicon is loaded
 *              || Pocket || Supertonic                (phonemize internally)
 *              || (VITS && ONNX metadata "frontend" == "characters")
 *
 * "true" says nothing about the language of the lexicon.
 */

#ifndef SHERPA_ONNX_TTS_ACCEPTS_TEXT_H
#define SHERPA_ONNX_TTS_ACCEPTS_TEXT_H

#include "sherpa-onnx-model-detect.h"
#include "onnx-model-metadata.h"

#include <string>
#include <unordered_map>

namespace sherpaonnx {

/** Upstream's OfflineTtsCharacterFrontend marker in a VITS model's metadata. */
inline constexpr const char* kVitsFrontendMetadataKey = "frontend";
inline constexpr const char* kVitsCharactersFrontend = "characters";

/**
 * True when the VITS model at \p modelPath declares frontend == "characters" (the key and
 * value upstream's OfflineTtsVitsModel reads). The metadata is read straight from the
 * protobuf (ReadOnnxMetadataProps): no ONNX Runtime session, no weights in memory. A read
 * failure counts as "no character frontend" and sets \p errorOut.
 */
inline bool VitsHasCharacterFrontend(const std::string& modelPath, std::string* errorOut = nullptr) {
    std::unordered_map<std::string, std::string> props;
    if (!model_detect::ReadOnnxMetadataProps(modelPath, &props)) {
        if (errorOut) *errorOut = "could not read ONNX metadata of " + modelPath;
        return false;
    }
    const auto it = props.find(kVitsFrontendMetadataKey);
    return it != props.end() && it->second == kVitsCharactersFrontend;
}

/** \p lexicon is the lexicon path(s) passed to the engine ("" when none); \p vitsModelPath only matters for VITS. */
inline bool TtsAcceptsText(
    TtsModelKind kind, const std::string& lexicon, const std::string& vitsModelPath,
    std::string* errorOut = nullptr) {
    if (!lexicon.empty()) return true;
    switch (kind) {
        case TtsModelKind::kPocket:
        case TtsModelKind::kSupertonic:
            return true;
        case TtsModelKind::kVits:
            return VitsHasCharacterFrontend(vitsModelPath, errorOut);
        default:
            return false;
    }
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_TTS_ACCEPTS_TEXT_H
