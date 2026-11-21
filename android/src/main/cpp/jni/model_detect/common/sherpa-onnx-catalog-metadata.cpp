/**
 * sherpa-onnx-catalog-metadata.cpp
 *
 * Derives catalog-style hints (languages, quantization, size tier) from model id strings.
 * Shared by TTS, Alignment, and future feature detectors. No filesystem access.
 */
#include "sherpa-onnx-catalog-metadata.h"
#include "sherpa-onnx-model-detect-helper.h"
#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpaonnx {
namespace {

using model_detect::ToLower;

static const char* kQuantUnknown = "unknown";
static const char* kSizeUnknown = "unknown";

static std::vector<std::string> SplitByChar(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == sep) {
            if (!cur.empty()) {
                out.push_back(cur);
                cur.clear();
            }
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

static bool IsFalsePositiveTwoLetter(const std::string& tok) {
    // hf/ll: TTS filename noise. sv: "speaker verification" (not Swedish; a real Swedish
    // locale like sv_SE is taken before this check). cn: region tag from zh-cn splits
    // (keep zh only).
    return tok == "hf" || tok == "ll" || tok == "sv" || tok == "cn";
}

static bool AllLowerAscii2(const std::string& t) {
    return t.size() == 2 && std::isalpha(static_cast<unsigned char>(t[0])) &&
           std::isalpha(static_cast<unsigned char>(t[1])) &&
           std::islower(static_cast<unsigned char>(t[0])) && std::islower(static_cast<unsigned char>(t[1]));
}

static bool AllUpperAscii2(const std::string& t) {
    return t.size() == 2 && std::isupper(static_cast<unsigned char>(t[0])) &&
           std::isupper(static_cast<unsigned char>(t[1]));
}

static bool IsLlCcPattern(const std::string& t) {
    return t.size() == 4 && std::islower(static_cast<unsigned char>(t[0])) && std::islower(static_cast<unsigned char>(t[1])) &&
           std::isupper(static_cast<unsigned char>(t[2])) && std::isupper(static_cast<unsigned char>(t[3]));
}

static void PushUniqueLang(std::vector<std::string>& out, const std::string& lang) {
    if (std::find(out.begin(), out.end(), lang) == out.end()) out.push_back(lang);
}

/** Language names written out in pack names ("zipformer-korean", "t-one-russian"). */
static const char* SpelledLanguageName(const std::string& lowerToken) {
    static const std::unordered_map<std::string, const char*> m = {
        {"arabic", "ar"},     {"cantonese", "yue"}, {"chinese", "zh"},   {"english", "en"},
        {"french", "fr"},     {"german", "de"},     {"italian", "it"},   {"japanese", "ja"},
        {"korean", "ko"},     {"mandarin", "zh"},   {"persian", "fa"},   {"polish", "pl"},
        {"portuguese", "pt"}, {"russian", "ru"},    {"spanish", "es"},   {"swedish", "sv"},
        {"thai", "th"},       {"turkish", "tr"},    {"ukrainian", "uk"}, {"vietnamese", "vi"},
    };
    auto it = m.find(lowerToken);
    return it == m.end() ? nullptr : it->second;
}

/**
 * Single-language speech corpora a pack is named after when its name has no language
 * ("zipformer-gigaspeech", "vits-vctk"). See DeriveCorpusLanguagesFromModelId.
 */
static const char* CorpusLanguage(const std::string& lowerToken) {
    static const std::unordered_map<std::string, const char*> m = {
        {"aishell", "zh"},     {"gigaspeech", "en"}, {"kespeech", "zh"},
        {"libriheavy", "en"},  {"librispeech", "en"}, {"libritts", "en"},
        {"ljs", "en"},         {"ljspeech", "en"},   {"reazonspeech", "ja"},
        {"vctk", "en"},        {"wenetspeech", "zh"},
    };
    auto it = m.find(lowerToken);
    return it == m.end() ? nullptr : it->second;
}

struct IdToken {
    std::string text;
    char sepBefore = '\0';
};

static std::vector<IdToken> SplitDashesUnderscoresWithSeparators(const std::string& s) {
    std::vector<IdToken> out;
    IdToken cur;
    char pendingSep = '\0';
    for (char c : s) {
        if (c == '-' || c == '_') {
            if (!cur.text.empty()) {
                out.push_back(cur);
                cur = IdToken{};
            }
            pendingSep = c;
        } else {
            if (cur.text.empty()) cur.sepBefore = pendingSep;
            cur.text += c;
        }
    }
    if (!cur.text.empty()) out.push_back(cur);
    return out;
}

static std::vector<std::string> CollectLanguagesFromTokens(const std::string& id) {
    const std::vector<IdToken> tokens = SplitDashesUnderscoresWithSeparators(id);
    std::vector<std::string> out;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const std::string& token = tokens[i].text;
        if (AllLowerAscii2(token)) {
            // ll_CC locale (sv_SE, en_US): always a language, even for noisy codes like sv.
            if (i + 1 < tokens.size() && tokens[i + 1].sepBefore == '_' &&
                AllUpperAscii2(tokens[i + 1].text)) {
                PushUniqueLang(out, token);
                ++i;
                continue;
            }
            // "giga-am": the GigaAM model family, not Amharic.
            if (token == "am" && i > 0 && ToLower(tokens[i - 1].text) == "giga") continue;
            if (!IsFalsePositiveTwoLetter(token)) PushUniqueLang(out, token);
            continue;
        }
        if (IsLlCcPattern(token)) {
            PushUniqueLang(out, ToLower(token.substr(0, 2)));
            continue;
        }
        if (const char* spelled = SpelledLanguageName(ToLower(token))) {
            PushUniqueLang(out, spelled);
        }
    }
    return out;
}

static const char* MmsIso639_2To1(const std::string& key) {
    static const std::unordered_map<std::string, const char*> m = {
        {"deu", "de"}, {"eng", "en"}, {"fra", "fr"}, {"rus", "ru"}, {"spa", "es"},
        {"tha", "th"}, {"ukr", "uk"},
    };
    auto it = m.find(key);
    return it == m.end() ? nullptr : it->second;
}

} // namespace

std::string BasenameLastPathComponent(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    return (pos == std::string::npos) ? path : path.substr(pos + 1);
}

std::string DeriveQuantization(const std::string& id) {
    std::string lower = model_detect::ToLower(id);
    if (lower.find("q4f16") != std::string::npos) return "q4f16";
    if (lower.find("int8") != std::string::npos && lower.find("quant") != std::string::npos) {
        return "int8-quantized";
    }
    if (lower.find("uint8") != std::string::npos || model_detect::ContainsWord(lower, "u8")) {
        return "uint8";
    }
    if (model_detect::ContainsWord(lower, "q8")) return "q8";
    if (lower.find("int8") != std::string::npos) return "int8";
    if (lower.find("int4") != std::string::npos || model_detect::ContainsWord(lower, "q4")) {
        return "int4";
    }
    if (lower.find("bf16") != std::string::npos) return "bf16";
    if (lower.find("fp16") != std::string::npos) return "fp16";
    if (lower.find("fp32") != std::string::npos) return "fp32";
    if (lower.find("quant") != std::string::npos) return "quantized";
    return kQuantUnknown;
}

std::string DeriveSizeTier(const std::string& id) {
    std::string lower = model_detect::ToLower(id);
    if (lower.find("tiny") != std::string::npos) return "tiny";
    if (lower.find("small") != std::string::npos) return "small";
    if (lower.find("medium") != std::string::npos) return "medium";
    if (lower.find("large") != std::string::npos) return "large";
    if (lower.find("low") != std::string::npos) return "small";
    return kSizeUnknown;
}

std::vector<std::string> DeriveLanguagesFromModelId(const std::string& id) {
    std::string lower = model_detect::ToLower(id);

    if (lower.size() >= 11 && lower.compare(0, 11, "vits-coqui-") == 0) {
        auto parts = SplitByChar(id, '-');
        if (parts.size() > 2) {
            const std::string& segment = parts[2];
            if (segment.size() == 2 && std::isalpha(static_cast<unsigned char>(segment[0])) &&
                std::isalpha(static_cast<unsigned char>(segment[1]))) {
                return {model_detect::ToLower(segment)};
            }
        }
    }

    if (lower.size() >= 9 && lower.compare(0, 9, "vits-mms-") == 0) {
        auto parts = SplitByChar(id, '-');
        if (parts.size() > 2) {
            std::string key = model_detect::ToLower(parts[2]);
            const char* mapped = MmsIso639_2To1(key);
            if (mapped) return {std::string(mapped)};
            if (key == "nan") return {"nan"};
        }
    }

    return CollectLanguagesFromTokens(id);
}

std::vector<std::string> DeriveCorpusLanguagesFromModelId(const std::string& id) {
    std::vector<std::string> out;
    for (const IdToken& token : SplitDashesUnderscoresWithSeparators(BasenameLastPathComponent(id))) {
        if (const char* lang = CorpusLanguage(ToLower(token.text))) PushUniqueLang(out, lang);
    }
    return out;
}

void FillDerivedCatalogMetadata(
    std::vector<PublicLanguageRow>& outLanguages,
    std::string& outQuantization,
    std::string& outSizeTier,
    const std::string& idForHeuristics
) {
    if (idForHeuristics.empty()) {
        return;
    }
    const auto hints = DeriveLanguagesFromModelId(idForHeuristics);
    outLanguages.clear();
    outLanguages.reserve(hints.size());
    for (const auto& hint : hints) {
        outLanguages.push_back(PublicLanguageRow{hint, hint});
    }
    outQuantization = DeriveQuantization(idForHeuristics);
    outSizeTier = DeriveSizeTier(idForHeuristics);
}

void FillDerivedCatalogMetadataFromBasename(
    std::vector<PublicLanguageRow>& outLanguages,
    std::string& outQuantization,
    std::string& outSizeTier,
    const std::string& dirPath
) {
    FillDerivedCatalogMetadata(outLanguages, outQuantization, outSizeTier, BasenameLastPathComponent(dirPath));
}

} // namespace sherpaonnx
