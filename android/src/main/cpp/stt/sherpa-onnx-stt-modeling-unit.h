#pragma once

#include <fstream>
#include <optional>
#include <string>

namespace sherpaonnx {

/**
 * The hotwords modeling unit to use when the caller gave none: "bpe" when the model has a BPE
 * vocabulary, "cjkchar+bpe" when its tokens also hold CJK characters, and "" (sherpa-onnx's
 * default "cjkchar") without a BPE vocabulary.
 */
inline std::string AutoHotwordsModelingUnit(const std::string &tokensPath,
                                            const std::string &bpeVocab) {
  if (bpeVocab.empty()) return "";
  std::ifstream in(tokensPath);
  std::string line;
  while (std::getline(in, line)) {
    // A token line is "<token> <id>"; CJK Unified Ideographs (U+4E00..U+9FFF) start with
    // UTF-8 lead bytes 0xE4..0xE9.
    const auto lead = static_cast<unsigned char>(line.empty() ? 0 : line[0]);
    if (lead >= 0xE4 && lead <= 0xE9) return "cjkchar+bpe";
  }
  return "bpe";
}

/** The failed option and its coded message of CheckHotwordsModelingUnit. */
struct HotwordsUnitError {
  const char* key;
  std::string message;
};

/**
 * The value checks of how hotwords are tokenized, shared by the offline and the streaming init
 * (resolve time, no model is loaded): `modelingUnit` ("cjkchar", "bpe", "cjkchar+bpe", or empty:
 * follow the model when hotwords are set) must be known, and a BPE unit needs `bpeVocab` (the
 * explicit one, else the one found for the model). nullopt when the options are usable.
 */
inline std::optional<HotwordsUnitError> CheckHotwordsModelingUnit(const std::string &modelingUnit,
                                                                  bool hasHotwords,
                                                                  const std::string &tokensPath,
                                                                  const std::string &bpeVocab) {
  std::string unit = modelingUnit;
  if (unit.empty() && hasHotwords) unit = AutoHotwordsModelingUnit(tokensPath, bpeVocab);
  if (unit.empty()) return std::nullopt;
  const bool needsBpe = unit == "bpe" || unit == "cjkchar+bpe";
  if (!needsBpe && unit != "cjkchar") {
    return HotwordsUnitError{"modelingUnit",
                             "STT_MODELING_UNIT_INVALID: modelingUnit must be 'cjkchar', 'bpe' or "
                             "'cjkchar+bpe', got '" + unit + "'"};
  }
  if (needsBpe && bpeVocab.empty()) {
    return HotwordsUnitError{"modelingUnit",
                             "STT_BPE_VOCAB_REQUIRED: modelingUnit '" + unit +
                                 "' needs bpeVocab (the model's bpe.vocab); none was given or found in the "
                                 "model directory"};
  }
  return std::nullopt;
}

}  // namespace sherpaonnx
