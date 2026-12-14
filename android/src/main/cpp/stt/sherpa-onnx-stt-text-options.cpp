/**
 * sherpa-onnx-stt-text-options.cpp
 *
 * The value and kind checks of the offline STT text options (see the header). No sherpa-onnx
 * library: the resolve step of the init and the host tests link it on their own.
 */

#include "sherpa-onnx-stt-text-options.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

#include "sherpa-onnx-stt-modeling-unit.h"

namespace sherpaonnx {

namespace fs = std::filesystem;

bool SttKindSupportsHotwords(SttModelKind kind) {
    return kind == SttModelKind::kTransducer || kind == SttModelKind::kNemoTransducer;
}

std::optional<std::string> ValidateSttHotwordsFile(const std::string& filePath) {
    if (filePath.empty()) return std::nullopt;
    try {
        if (!fs::exists(filePath)) return "Hotwords file does not exist: " + filePath;
        if (!fs::is_regular_file(filePath)) return "Hotwords path is not a file: " + filePath;
        std::ifstream f(filePath, std::ios::binary);
        if (!f) return "Hotwords file is not readable: " + filePath;
        std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        f.close();
        if (content.find('\0') != std::string::npos) return "Hotwords file contains null bytes (not a valid text file).";
        // A letter is an ASCII letter or any byte of a multi-byte UTF-8 character (a lead or
        // continuation byte >= 0x80), so "深度学习" or "Müller" is a valid hotword.
        auto hasLetter = [](const std::string& s) -> bool {
            for (unsigned char uc : s) {
                if (uc >= 0x80 || std::isalpha(uc)) return true;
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

std::optional<SttTextOptionError> CheckSttTextOptions(SttModelKind kind, const SttModelPaths& paths,
                                                      const std::string& hotwordsFile,
                                                      const std::string& modelingUnit,
                                                      const std::string& bpeVocab) {
    const bool hasHotwords = !hotwordsFile.empty();
    const std::string& vocab = bpeVocab.empty() ? paths.bpeVocab : bpeVocab;
    if (const auto unitErr = CheckHotwordsModelingUnit(modelingUnit, hasHotwords, paths.tokens, vocab)) {
        return SttTextOptionError{unitErr->key, unitErr->message};
    }
    if (hasHotwords) {
        if (!SttKindSupportsHotwords(kind)) {
            return SttTextOptionError{
                "hotwordsFile",
                "STT_HOTWORDS_UNSUPPORTED: Hotwords are only supported for transducer models "
                "(transducer, nemo_transducer). Current model type is not transducer."};
        }
        if (auto validateErr = ValidateSttHotwordsFile(hotwordsFile)) {
            return SttTextOptionError{"hotwordsFile", "STT_HOTWORDS_FILE_INVALID: " + *validateErr};
        }
    }
    return std::nullopt;
}

bool OfflineConfigSupportsKind(SttModelKind kind) {
    // The kinds ApplyModelPaths (sherpa-onnx-stt-offline-config.cpp) builds a config for; a host
    // test keeps the two lists equal.
    switch (kind) {
        case SttModelKind::kTransducer:
        case SttModelKind::kNemoTransducer:
        case SttModelKind::kParaformer:
        case SttModelKind::kNemoCtc:
        case SttModelKind::kWenetCtc:
        case SttModelKind::kSenseVoice:
        case SttModelKind::kZipformerCtc:
        case SttModelKind::kWhisper:
        case SttModelKind::kFunAsrNano:
        case SttModelKind::kQwen3Asr:
        case SttModelKind::kCohereTranscribe:
        case SttModelKind::kFireRedAsr:
        case SttModelKind::kMoonshine:
        case SttModelKind::kMoonshineV2:
        case SttModelKind::kDolphin:
        case SttModelKind::kCanary:
        case SttModelKind::kOmnilingual:
        case SttModelKind::kMedAsr:
        case SttModelKind::kTeleSpeechCtc:
            return true;
        default:
            return false;
    }
}

}  // namespace sherpaonnx
