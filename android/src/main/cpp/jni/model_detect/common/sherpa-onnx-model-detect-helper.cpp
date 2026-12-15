/**
 * sherpa-onnx-model-detect-helper.cpp
 *
 * Purpose: Shared filesystem and string helpers for model detection (file/dir listing, token-based
 * ONNX search, path resolution). Used by sherpa-onnx-model-detect-stt.cpp and -tts.cpp on Android.
 */
#include "sherpa-onnx-model-detect-helper.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <fstream>
#include <system_error>
#include <utility>
#include <vector>

#if __cplusplus >= 201703L && __has_include(<filesystem>)
#include <filesystem>
namespace fs = std::filesystem;
#elif __has_include(<experimental/filesystem>)
#include <experimental/filesystem>
namespace fs = std::experimental::filesystem;
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace sherpaonnx {
namespace model_detect {

namespace {

bool EndsWith(const std::string& value, const std::string& suffix) {
    if (suffix.size() > value.size()) return false;
    return std::equal(suffix.rbegin(), suffix.rend(), value.rbegin());
}

bool ContainsToken(const std::string& value, const std::string& token) {
    return value.find(token) != std::string::npos;
}

bool IsOnnxOrOrtFile(const FileEntry& entry) {
    return EndsWith(entry.nameLower, ".onnx") || EndsWith(entry.nameLower, ".ort");
}

}  // namespace

std::string BaseName(const std::string& path) {
    size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) return path;
    return path.substr(pos + 1);
}

std::string DirLeafName(const std::string& path) {
    size_t end = path.size();
    while (end > 0 && (path[end - 1] == '/' || path[end - 1] == '\\')) --end;
    return BaseName(path.substr(0, end));
}

bool TokensLookLikeAsrVocabulary(const std::string& tokensPath) {
    // At most 4 KiB or 64 non-empty lines of the file are looked at.
    constexpr size_t kMaxBytes = 4096;
    constexpr size_t kMaxLines = 64;
    std::ifstream in(tokensPath, std::ios::binary);
    if (!in) return false;
    std::string buf(kMaxBytes, '\0');
    in.read(&buf[0], static_cast<std::streamsize>(kMaxBytes));
    buf.resize(static_cast<size_t>(in.gcount()));
    // A cut at 4 KiB may end inside a line: drop that partial last line.
    const bool cut = buf.size() == kMaxBytes && in.peek() != std::ifstream::traits_type::eof();
    if (cut) {
        const size_t lastNl = buf.rfind('\n');
        buf.resize(lastNl == std::string::npos ? 0 : lastNl + 1);
    }
    // A UTF-8 byte order mark belongs to no token.
    if (buf.compare(0, 3, "\xEF\xBB\xBF") == 0) buf.erase(0, 3);

    struct Line {
        std::string token;
        std::string rest;
    };
    std::vector<Line> lines;
    size_t pos = 0;
    while (pos < buf.size() && lines.size() < kMaxLines) {
        const size_t nl = buf.find('\n', pos);
        std::string line = buf.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? buf.size() : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t start = line.find_first_not_of(" \t");
        if (start == std::string::npos) continue;
        const size_t stop = line.find_first_of(" \t", start);
        Line l;
        l.token = line.substr(start, stop == std::string::npos ? std::string::npos : stop - start);
        if (stop != std::string::npos) {
            const size_t restStart = line.find_first_not_of(" \t", stop);
            if (restStart != std::string::npos) l.rest = line.substr(restStart);
        }
        lines.push_back(std::move(l));
    }

    // Piper / melo symbol tables start with "_", "^", "$": TTS-shaped even when later lines look odd.
    if (lines.size() >= 3 && lines[0].token == "_" && lines[1].token == "^" && lines[2].token == "$") {
        return false;
    }

    static const char* const kSpecials[] = {"<blk>", "<blank>", "<sos/eos>", "<sos>", "<eos>",
                                            "<s>", "</s>", "<unk>", "<pad>", "<eps>"};
    for (const Line& l : lines) {
        const std::string lower = ToLower(l.token);
        for (const char* s : kSpecials) {
            if (lower == s) return true;
        }
        // First byte token of a Whisper vocabulary (base64 "!").
        if (l.token == "IQ==") return true;
    }

    return false;
}

std::string ChooseBestModelFile(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& excludeTokens,
    const std::string& preferQuant
) {
    // Quantization rule, per call (every detector calls this once per model role): prefer the
    // largest file of the requested variant; when this role has no file of that variant, fall back
    // to the largest file of any other variant. A mixed pack (decoder fp32 only, joiner int8 only)
    // therefore still forms a complete set under either preference.
    const bool hasPreference = !preferQuant.empty() && preferQuant != "auto";
    std::string chosen;
    std::uint64_t bestSize = 0;
    std::string fallback;
    std::uint64_t fallbackSize = 0;

    for (const auto& entry : files) {
        if (!IsOnnxOrOrtFile(entry)) continue;

        bool hasExcluded = false;
        for (const auto& token : excludeTokens) {
            if (ContainsToken(entry.nameLower, token)) {
                hasExcluded = true;
                break;
            }
        }
        if (hasExcluded) continue;

        if (entry.size >= fallbackSize) {
            fallbackSize = entry.size;
            fallback = entry.path;
        }

        if (hasPreference && !MatchesQuantization(entry.nameLower, preferQuant)) continue;

        if (entry.size >= bestSize) {
            bestSize = entry.size;
            chosen = entry.path;
        }
    }

    return chosen.empty() ? fallback : chosen;
}

// The throwing std::filesystem overloads raise filesystem_error for any stat failure other than
// "not found" (for example EACCES on a folder outside the app's storage scope). Detection runs
// on a JNI thread, where an escaping exception aborts the app, so every call here uses the
// error_code overloads and treats a failure as "not there".
bool FileExists(const std::string& path) {
#if __cplusplus >= 201703L && __has_include(<filesystem>)
    std::error_code ec;
    return std::filesystem::exists(path, ec) && !ec;
#elif __has_include(<experimental/filesystem>)
    std::error_code ec;
    return std::experimental::filesystem::exists(path, ec) && !ec;
#else
    struct stat buffer;
    return (stat(path.c_str(), &buffer) == 0);
#endif
}

bool IsDirectory(const std::string& path) {
#if __cplusplus >= 201703L && __has_include(<filesystem>)
    std::error_code ec;
    return std::filesystem::is_directory(path, ec) && !ec;
#elif __has_include(<experimental/filesystem>)
    std::error_code ec;
    return std::experimental::filesystem::is_directory(path, ec) && !ec;
#else
    struct stat buffer;
    if (stat(path.c_str(), &buffer) != 0) return false;
    return S_ISDIR(buffer.st_mode);
#endif
}

std::string AccessDeniedHint(const std::string& path) {
#if __cplusplus >= 201703L && __has_include(<filesystem>)
    std::error_code ec;
    (void)std::filesystem::status(path, ec);
    if (ec == std::errc::permission_denied) return " (permission denied)";
#else
    struct stat buffer;
    if (stat(path.c_str(), &buffer) != 0 && errno == EACCES) return " (permission denied)";
#endif
    return "";
}

std::vector<std::string> ListDirectories(const std::string& path) {
    std::vector<std::string> results;
#if __cplusplus >= 201703L && __has_include(<filesystem>)
    std::error_code ec;
    fs::directory_iterator it(path, ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code entryEc;
        if (it->is_directory(entryEc) && !entryEc) {
            results.push_back(it->path().string());
        }
    }
#elif __has_include(<experimental/filesystem>)
    std::error_code ec;
    fs::directory_iterator it(path, ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code entryEc;
        if (it->is_directory(entryEc) && !entryEc) {
            results.push_back(it->path().string());
        }
    }
#else
    DIR* dir = opendir(path.c_str());
    if (!dir) return results;
    while (auto* entry = readdir(dir)) {
        if (!entry->d_name) continue;
        std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        std::string full = path + "/" + name;
        struct stat st;
        if (stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            results.push_back(full);
        }
    }
    closedir(dir);
#endif
    return results;
}

std::vector<FileEntry> ListFiles(const std::string& path) {
    std::vector<FileEntry> results;
#if __cplusplus >= 201703L && __has_include(<filesystem>)
    std::error_code ec;
    fs::directory_iterator it(path, ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code entryEc;
        if (!it->is_regular_file(entryEc) || entryEc) continue;
        const std::uint64_t size = static_cast<std::uint64_t>(it->file_size(entryEc));
        if (entryEc) continue;
        FileEntry file;
        file.path = it->path().string();
        file.name = it->path().filename().string();
        file.nameLower = ToLower(file.name);
        file.size = size;
        results.push_back(file);
    }
#elif __has_include(<experimental/filesystem>)
    std::error_code ec;
    fs::directory_iterator it(path, ec);
    for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::error_code entryEc;
        if (!it->is_regular_file(entryEc) || entryEc) continue;
        const std::uint64_t size = static_cast<std::uint64_t>(it->file_size(entryEc));
        if (entryEc) continue;
        FileEntry file;
        file.path = it->path().string();
        file.name = it->path().filename().string();
        file.nameLower = ToLower(file.name);
        file.size = size;
        results.push_back(file);
    }
#else
    DIR* dir = opendir(path.c_str());
    if (!dir) return results;
    while (auto* entry = readdir(dir)) {
        if (!entry->d_name) continue;
        std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        std::string full = path + "/" + name;
        struct stat st;
        if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            FileEntry file;
            file.path = full;
            file.name = name;
            file.nameLower = ToLower(name);
            file.size = static_cast<std::uint64_t>(st.st_size);
            results.push_back(file);
        }
    }
    closedir(dir);
#endif
    return results;
}

std::vector<FileEntry> ListFilesRecursive(const std::string& path, int maxDepth) {
    std::vector<FileEntry> results = ListFiles(path);
    if (maxDepth <= 0) return results;

    for (const auto& dir : ListDirectories(path)) {
        auto nested = ListFilesRecursive(dir, maxDepth - 1);
        results.insert(results.end(), nested.begin(), nested.end());
    }

    return results;
}

std::string ToLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string FindFileByName(const std::vector<FileEntry>& files, const std::string& fileName) {
    std::string target = ToLower(fileName);
    for (const auto& entry : files) {
        if (entry.nameLower == target) {
            return entry.path;
        }
    }
    return "";
}

std::string FindFileEndingWith(const std::vector<FileEntry>& files, const std::string& suffix) {
    std::string targetSuffix = ToLower(suffix);
    for (const auto& entry : files) {
        if (entry.nameLower == targetSuffix) return entry.path;
    }
    for (const auto& entry : files) {
        if (targetSuffix.size() <= entry.nameLower.size() &&
            std::equal(targetSuffix.rbegin(), targetSuffix.rend(), entry.nameLower.rbegin())) {
            return entry.path;
        }
    }
    return "";
}

std::vector<size_t> PreferQuantizedIndices(
    const std::vector<std::string>& namesLower,
    const std::string& preferQuant
) {
    std::vector<size_t> preferred;
    std::vector<size_t> all;
    for (size_t i = 0; i < namesLower.size(); ++i) {
        all.push_back(i);
        if (MatchesQuantization(namesLower[i], preferQuant)) preferred.push_back(i);
    }
    return preferred.empty() ? all : preferred;
}

bool MatchesQuantization(const std::string& nameLower, const std::string& quant) {
    std::string q = ToLower(quant);
    if (q.empty() || q == "auto") return true;

    if (q == "q4f16") {
        return nameLower.find("q4f16") != std::string::npos;
    }
    if (q == "q8") {
        return ContainsWord(nameLower, "q8") ||
               nameLower.find("int8") != std::string::npos ||
               nameLower.find("quantized") != std::string::npos;
    }
    if (q == "int8" || q == "int8-quantized") {
        return nameLower.find("int8") != std::string::npos ||
               ContainsWord(nameLower, "q8");
    }
    if (q == "fp16") {
        return nameLower.find("fp16") != std::string::npos &&
               nameLower.find("q4f16") == std::string::npos;
    }
    if (q == "int4") {
        return nameLower.find("int4") != std::string::npos ||
               ContainsWord(nameLower, "q4");
    }
    if (q == "uint8") {
        return nameLower.find("uint8") != std::string::npos ||
               ContainsWord(nameLower, "u8");
    }
    if (q == "bf16") {
        return nameLower.find("bf16") != std::string::npos;
    }
    if (q == "fp32" || q == "unquantized") {
        return nameLower.find("int8") == std::string::npos &&
               nameLower.find("fp16") == std::string::npos &&
               nameLower.find("int4") == std::string::npos &&
               nameLower.find("uint8") == std::string::npos &&
               nameLower.find("bf16") == std::string::npos &&
               nameLower.find("quant") == std::string::npos &&
               nameLower.find("q4f16") == std::string::npos &&
               !ContainsWord(nameLower, "q4") &&
               !ContainsWord(nameLower, "q8") &&
               !ContainsWord(nameLower, "u8");
    }
    return nameLower.find(q) != std::string::npos;
}

std::string FindOnnxByToken(
    const std::vector<FileEntry>& files,
    const std::string& token,
    const std::string& preferQuant
) {
    std::vector<FileEntry> matches;
    std::string tokenLower = ToLower(token);
    for (const auto& entry : files) {
        if (!IsOnnxOrOrtFile(entry)) continue;
        if (ContainsToken(entry.nameLower, tokenLower)) {
            matches.push_back(entry);
        }
    }

    if (matches.empty()) return "";

    std::vector<std::string> emptyTokens;
    return ChooseBestModelFile(matches, emptyTokens, preferQuant);
}

std::string FindOnnxByToken(
    const std::vector<FileEntry>& files,
    const std::string& token,
    const std::optional<bool>& preferInt8
) {
    std::string quant = "";
    if (preferInt8.has_value()) {
        quant = preferInt8.value() ? "int8" : "fp32";
    }
    return FindOnnxByToken(files, token, quant);
}

std::string FindOnnxByAnyToken(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& tokens,
    const std::string& preferQuant
) {
    for (const auto& token : tokens) {
        std::string match = FindOnnxByToken(files, token, preferQuant);
        if (!match.empty()) return match;
    }
    return "";
}

std::string FindOnnxByAnyToken(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& tokens,
    const std::optional<bool>& preferInt8
) {
    std::string quant = "";
    if (preferInt8.has_value()) {
        quant = preferInt8.value() ? "int8" : "fp32";
    }
    return FindOnnxByAnyToken(files, tokens, quant);
}

std::string FindOnnxByAnyTokenExcluding(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& tokens,
    const std::vector<std::string>& excludeInName,
    const std::string& preferQuant
) {
    for (const auto& token : tokens) {
        std::string tokenLower = ToLower(token);
        std::vector<FileEntry> matches;
        for (const auto& entry : files) {
            if (!IsOnnxOrOrtFile(entry)) continue;
            if (!ContainsToken(entry.nameLower, tokenLower)) continue;
            bool excluded = false;
            for (const auto& ex : excludeInName) {
                std::string exLower = ToLower(ex);
                if (ContainsToken(entry.nameLower, exLower)) {
                    excluded = true;
                    break;
                }
            }
            if (!excluded) matches.push_back(entry);
        }
        if (matches.empty()) continue;
        std::vector<std::string> emptyTokens;
        std::string chosen = ChooseBestModelFile(matches, emptyTokens, preferQuant);
        if (!chosen.empty()) return chosen;
    }
    return "";
}

std::string FindOnnxByAnyTokenExcluding(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& tokens,
    const std::vector<std::string>& excludeInName,
    const std::optional<bool>& preferInt8
) {
    std::string quant = "";
    if (preferInt8.has_value()) {
        quant = preferInt8.value() ? "int8" : "fp32";
    }
    return FindOnnxByAnyTokenExcluding(files, tokens, excludeInName, quant);
}

std::string FindLargestOnnx(const std::vector<FileEntry>& files) {
    std::vector<std::string> emptyTokens;
    return ChooseBestModelFile(files, emptyTokens, "");
}

std::string FindLargestOnnxExcludingTokens(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& excludeTokens
) {
    return ChooseBestModelFile(files, excludeTokens, "");
}

bool ContainsWord(const std::string& haystack, const std::string& word) {
    if (word.empty()) return false;
    size_t pos = 0;
    auto isSep = [](char c) {
        return c == '\0' || c == '/' || c == '-' || c == '_' || c == '.' || c == ' ';
    };
    while ((pos = haystack.find(word, pos)) != std::string::npos) {
        char before = (pos == 0) ? '\0' : haystack[pos - 1];
        size_t afterPos = pos + word.size();
        char after = (afterPos >= haystack.size()) ? '\0' : haystack[afterPos];
        if (isSep(before) && isSep(after)) return true;
        pos++;
    }
    return false;
}

std::string FindDirectoryUnderRoot(
    const std::vector<FileEntry>& files,
    const std::string& rootDir,
    const std::string& dirName
) {
    if (dirName.empty()) return "";
    const std::string needle = "/" + dirName + "/";
    const size_t dirPathLen = 1 + dirName.size();
    for (const auto& entry : files) {
        if (entry.path.size() < rootDir.size() + needle.size()) continue;
        if (entry.path.compare(0, rootDir.size(), rootDir) != 0) continue;
        size_t pos = entry.path.find(needle, rootDir.size());
        if (pos != std::string::npos) {
            return entry.path.substr(0, pos + dirPathLen);
        }
    }
    return "";
}

std::vector<LexiconCandidate> FindLexiconCandidates(
    const std::vector<FileEntry>& files,
    const std::string& rootDir
) {
    std::vector<LexiconCandidate> candidates;
    const size_t rootLen = rootDir.size();
    for (const auto& entry : files) {
        if (entry.path.size() <= rootLen) continue;
        if (rootLen > 0) {
            if (entry.path.compare(0, rootLen, rootDir) != 0) continue;
            // Enforce path boundary: if rootDir doesn't end with '/', require '/' after it
            if (rootDir.back() != '/' && entry.path[rootLen] != '/') continue;
        }
        std::string base = BaseName(entry.path);
        if (base.empty()) continue;
        std::string baseLower = ToLower(base);
        if (baseLower == "lexicon.txt") {
            candidates.push_back({entry.path, "default"});
        } else if (baseLower.size() > 12 &&
                   baseLower.compare(0, 8, "lexicon-") == 0 &&
                   baseLower.compare(baseLower.size() - 4, 4, ".txt") == 0) {
            std::string languageId = baseLower.substr(8, baseLower.size() - 12);
            candidates.push_back({entry.path, languageId});
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const LexiconCandidate& a, const LexiconCandidate& b) {
        if (a.languageId == b.languageId) return a.path < b.path;
        if (a.languageId == "default") return true;
        if (b.languageId == "default") return false;
        return a.languageId < b.languageId;
    });
    return candidates;
}

std::string ResolveLexiconPath(
    const std::vector<LexiconCandidate>& candidates,
    const std::string& languageId
) {
    if (candidates.empty()) {
        return "";
    }
    if (!languageId.empty()) {
        for (const auto& c : candidates) {
            if (c.languageId == languageId) {
                return c.path;
            }
        }
        return "";
    }
    return candidates[0].path;
}

bool Qwen3TokenizerDirHasVocabAndMerges(
    const std::vector<FileEntry>& files,
    const std::string& dirRaw
) {
    std::string dir = dirRaw;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\'))
        dir.pop_back();
    if (dir.empty()) return false;
    bool hasVocab = false;
    bool hasMerges = false;
    const std::string prefix = dir + "/";
    for (const auto& e : files) {
        if (e.path.size() <= prefix.size()) continue;
        if (e.path.compare(0, prefix.size(), prefix) != 0) continue;
        std::string rest = e.path.substr(prefix.size());
        if (rest.find('/') != std::string::npos || rest.find('\\') != std::string::npos) continue;
        if (e.nameLower == "vocab.json") hasVocab = true;
        if (e.nameLower == "merges.txt") hasMerges = true;
    }
    if (hasVocab && hasMerges) return true;
    return FileExists(dir + "/vocab.json") && FileExists(dir + "/merges.txt");
}

} // namespace model_detect
} // namespace sherpaonnx
