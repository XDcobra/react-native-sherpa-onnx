/**
 * sherpa-onnx-tts-lexicon.h
 *
 * Which detected lexicon file(s) a TTS engine loads at init.
 */

#ifndef SHERPA_ONNX_TTS_LEXICON_H
#define SHERPA_ONNX_TTS_LEXICON_H

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"

#include <string>
#include <vector>

namespace sherpaonnx {

/**
 * Lexicon path for the engine config.
 *
 * Most models load one lexicon, so several files are a choice: \p languageId picks
 * one, otherwise the first sorted candidate wins (ResolveLexiconPath).
 *
 * ZipVoice is bilingual (zh + en) and has no other text frontend: a word missing
 * from every loaded lexicon is skipped without an error. Without \p languageId it
 * therefore loads all candidates, joined with ',' as upstream expects (e.g.
 * "lexicon.txt,lexicon-en-us.txt").
 *
 * This is the pack's own content only. An explicit lexicon from the init options
 * replaces all of it (see the engine wrapper).
 */
inline std::string ResolveTtsLexiconPaths(
    TtsModelKind kind,
    const std::vector<model_detect::LexiconCandidate>& candidates,
    const std::string& languageId = ""
) {
    if (kind != TtsModelKind::kZipvoice || !languageId.empty() || candidates.size() < 2) {
        return model_detect::ResolveLexiconPath(candidates, languageId);
    }
    std::string joined;
    for (const auto& c : candidates) {
        if (c.path.empty()) continue;
        if (!joined.empty()) joined += ',';
        joined += c.path;
    }
    return joined;
}

/**
 * True for the model kinds whose engine reads several lexicon files joined with ','
 * (Matcha, Kokoro, Kitten, ZipVoice). VITS loads exactly one; Pocket and Supertonic have
 * no lexicon at all.
 */
inline bool TtsKindAcceptsSeveralLexicons(TtsModelKind kind) {
    return kind == TtsModelKind::kMatcha || kind == TtsModelKind::kKokoro ||
           kind == TtsModelKind::kKitten || kind == TtsModelKind::kZipvoice;
}

/**
 * Checks an explicit lexicon list from the init options (',' joined paths).
 * \return "" when the list can be used for \p kind, otherwise a message for the caller.
 */
inline std::string ValidateExplicitTtsLexicon(TtsModelKind kind, const std::string& lexicon) {
    if (lexicon.empty()) return "";
    if (kind == TtsModelKind::kPocket || kind == TtsModelKind::kSupertonic) {
        return "This TTS model type has no lexicon; remove the lexicon option";
    }
    if (lexicon.find(',') != std::string::npos && !TtsKindAcceptsSeveralLexicons(kind)) {
        return "This TTS model type loads a single lexicon; pass one lexicon file";
    }
    return "";
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_TTS_LEXICON_H
