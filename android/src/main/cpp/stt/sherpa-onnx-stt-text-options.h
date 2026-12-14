#pragma once

/**
 * The value and kind checks of the offline STT text options (modeling unit, BPE vocabulary,
 * hotwords) and the list of model kinds the offline recognizer builds. They run at resolve time
 * (ResolveSttInit), before an engine is released or loaded. Links no sherpa-onnx library.
 */

#include <optional>
#include <string>

#include "sherpa-onnx-model-detect.h"

namespace sherpaonnx {

/** True for the model kinds the offline recognizer builds (FillOfflineModelConfig knows them). */
bool OfflineConfigSupportsKind(SttModelKind kind);

/** The failed option and the coded message of CheckSttTextOptions. */
struct SttTextOptionError {
    const char* key;
    std::string message;
};

/**
 * The value and kind checks of the offline text options, run by ResolveSttInit before anything is
 * released: the modeling unit value and its BPE vocabulary (`STT_MODELING_UNIT_INVALID`,
 * `STT_BPE_VOCAB_REQUIRED`), hotwords for a kind that supports them (`STT_HOTWORDS_UNSUPPORTED`)
 * and a usable hotwords file (`STT_HOTWORDS_FILE_INVALID`). `bpeVocab` empty: the vocabulary of
 * `paths`. nullopt when the options are usable.
 */
std::optional<SttTextOptionError> CheckSttTextOptions(SttModelKind kind, const SttModelPaths& paths,
                                                      const std::string& hotwordsFile,
                                                      const std::string& modelingUnit,
                                                      const std::string& bpeVocab);

/** Hotwords are supported for transducer and NeMo transducer (sherpa-onnx; NeMo: #3077). */
bool SttKindSupportsHotwords(SttModelKind kind);

/** The error message when the hotwords file is invalid, else nullopt. */
std::optional<std::string> ValidateSttHotwordsFile(const std::string& filePath);

}  // namespace sherpaonnx
