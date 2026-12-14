#ifndef SHERPA_ONNX_MODEL_PATH_FILL_H
#define SHERPA_ONNX_MODEL_PATH_FILL_H

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-validate-online-stt.h"
#include <cstddef>
#include <map>
#include <string>

namespace sherpaonnx {

// The one path <-> string-map conversion of every detect result type, shared by Android (the JNI
// wrappers under jni/model_detect and the OCR detect, through PutPathsMap in
// sherpa-onnx-detect-jni-common.h) and iOS (the bridges include this header and turn the map into
// their `paths` dictionary with PathsMapToNSDictionary in ios/detect/native). No wrapper or bridge
// keeps a key list of its own, and Kotlin hands the map on to JS unchanged (DetectPaths.kt). The
// STT and TTS bridges convert their detect result the same way (SttModelPathsToStringMap, which also
// covers the online STT keys, and TtsModelPathsToStringMap); a result without any path has no
// `paths` key on either platform.

/** One path of a model-paths struct: its key in the string map and its place in the struct. */
template <typename P>
struct PathField {
    const char* key;
    std::string& (*ref)(P&);
    const std::string& (*cref)(const P&);
};

template <typename P>
struct PathTable {
    const PathField<P>* fields;
    size_t size;
    const PathField<P>* begin() const { return fields; }
    const PathField<P>* end() const { return fields + size; }
};

/**
 * The one key list of a model-paths type (specialised in sherpa-onnx-model-path-fill.cpp for every
 * type below). Everything that converts paths to and from a string map goes through it.
 */
template <typename P>
const PathTable<P>& ModelPathFields();

template <>
const PathTable<SttModelPaths>& ModelPathFields<SttModelPaths>();
template <>
const PathTable<TtsModelPaths>& ModelPathFields<TtsModelPaths>();
template <>
const PathTable<VadModelPaths>& ModelPathFields<VadModelPaths>();
template <>
const PathTable<EnhancementModelPaths>& ModelPathFields<EnhancementModelPaths>();
template <>
const PathTable<SeparationModelPaths>& ModelPathFields<SeparationModelPaths>();
template <>
const PathTable<SpeakerEmbeddingModelPaths>& ModelPathFields<SpeakerEmbeddingModelPaths>();
template <>
const PathTable<DiarizationModelPaths>& ModelPathFields<DiarizationModelPaths>();
template <>
const PathTable<PunctuationModelPaths>& ModelPathFields<PunctuationModelPaths>();
template <>
const PathTable<AlignmentModelPaths>& ModelPathFields<AlignmentModelPaths>();
template <>
const PathTable<OcrModelPaths>& ModelPathFields<OcrModelPaths>();
template <>
const PathTable<LanguageIdModelPaths>& ModelPathFields<LanguageIdModelPaths>();
template <>
const PathTable<KwsModelPaths>& ModelPathFields<KwsModelPaths>();
template <>
const PathTable<AudioTaggingModelPaths>& ModelPathFields<AudioTaggingModelPaths>();
template <>
const PathTable<OnlineSttModelPaths>& ModelPathFields<OnlineSttModelPaths>();

/** The non-empty paths of `paths` by key: what the Java/Swift layers and the custom init read. */
template <typename P>
std::map<std::string, std::string> ModelPathsToStringMap(const P& paths) {
    std::map<std::string, std::string> out;
    for (const PathField<P>& f : ModelPathFields<P>()) {
        const std::string& value = f.cref(paths);
        if (!value.empty()) out.emplace(f.key, value);
    }
    return out;
}

/** Sets every path whose key is in `paths` with a non-empty value; the others keep their value. */
template <typename P>
void FillModelPathsFromStringMap(const std::map<std::string, std::string>& paths, P& out) {
    for (const PathField<P>& f : ModelPathFields<P>()) {
        const auto it = paths.find(f.key);
        if (it != paths.end() && !it->second.empty()) f.ref(out) = it->second;
    }
}

void FillSttModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SttModelPaths& out
);

void FillTtsModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    TtsModelPaths& out
);

void FillVadModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    VadModelPaths& out
);

void FillEnhancementModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    EnhancementModelPaths& out
);

void FillSeparationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SeparationModelPaths& out
);

void FillSpeakerEmbeddingModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    SpeakerEmbeddingModelPaths& out
);

void FillDiarizationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    DiarizationModelPaths& out
);

void FillPunctuationModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    PunctuationModelPaths& out
);

void FillAlignmentModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    AlignmentModelPaths& out
);

void FillOcrModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    OcrModelPaths& out
);

void FillLanguageIdModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    LanguageIdModelPaths& out
);

void FillKwsModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    KwsModelPaths& out
);

void FillAudioTaggingModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    AudioTaggingModelPaths& out
);

void FillOnlineSttModelPathsFromStringMap(
    const std::map<std::string, std::string>& paths,
    OnlineSttModelPaths& out
);

std::map<std::string, std::string> SttModelPathsToStringMap(const SttModelPaths& paths);
std::map<std::string, std::string> TtsModelPathsToStringMap(const TtsModelPaths& paths);
std::map<std::string, std::string> VadModelPathsToStringMap(const VadModelPaths& paths);
std::map<std::string, std::string> EnhancementModelPathsToStringMap(
    const EnhancementModelPaths& paths);
std::map<std::string, std::string> SeparationModelPathsToStringMap(
    const SeparationModelPaths& paths);
std::map<std::string, std::string> SpeakerEmbeddingModelPathsToStringMap(
    const SpeakerEmbeddingModelPaths& paths);
std::map<std::string, std::string> DiarizationModelPathsToStringMap(
    const DiarizationModelPaths& paths);
std::map<std::string, std::string> PunctuationModelPathsToStringMap(
    const PunctuationModelPaths& paths);
std::map<std::string, std::string> AlignmentModelPathsToStringMap(
    const AlignmentModelPaths& paths);
std::map<std::string, std::string> OcrModelPathsToStringMap(
    const OcrModelPaths& paths);
/**
 * The directory a custom OCR init works from when the caller gave no modelDir: the parent of the
 * first set path among the anchor files (det, vision_encoder, manifest, rec, tokenizer), else of
 * the first set path of any key. Empty when no path is set.
 */
std::string OcrModelDirFromPaths(const OcrModelPaths& paths);
std::map<std::string, std::string> LanguageIdModelPathsToStringMap(
    const LanguageIdModelPaths& paths);
std::map<std::string, std::string> KwsModelPathsToStringMap(
    const KwsModelPaths& paths);
std::map<std::string, std::string> AudioTaggingModelPathsToStringMap(
    const AudioTaggingModelPaths& paths);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_MODEL_PATH_FILL_H
