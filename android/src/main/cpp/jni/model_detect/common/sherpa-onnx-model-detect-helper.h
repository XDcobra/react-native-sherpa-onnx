#ifndef SHERPA_ONNX_MODEL_DETECT_HELPER_H
#define SHERPA_ONNX_MODEL_DETECT_HELPER_H

#include "../../../common/AsciiCase.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {
namespace model_detect {

struct FileEntry {
    std::string path;
    std::string name;
    std::string nameLower;
    std::uint64_t size = 0;
};

bool FileExists(const std::string& path);
bool IsDirectory(const std::string& path);
/** Non-throwing. Returns " (permission denied)" when \p path cannot be read because of access rights,
 *  else an empty string. Appended to "does not exist or is not a directory" errors. */
std::string AccessDeniedHint(const std::string& path);
std::vector<std::string> ListDirectories(const std::string& path);
std::vector<FileEntry> ListFiles(const std::string& path);
std::vector<FileEntry> ListFilesRecursive(const std::string& path, int maxDepth = 2);
using sherpaonnx::ToLower;  // the one shared ASCII lower-casing (common/AsciiCase.h)
std::string BaseName(const std::string& path);
/** Last path component with trailing separators ignored ("/a/b/" -> "b"). Name hints use this, never parent folders. */
std::string DirLeafName(const std::string& path);

/**
 * True when the first lines of a `tokens.txt` look like an ASR vocabulary (blank / sos / eos /
 * unk specials such as "<blk>", "<sos/eos>", or the Whisper token "IQ==") and not like a
 * piper / melo TTS symbol table ("_", "^", "$" first). Symbol tables without such a special
 * (melo, ARPAbet, pinyin) are not ASR-shaped. A UTF-8 byte order mark is ignored. False for a
 * missing or unreadable file.
 */
bool TokensLookLikeAsrVocabulary(const std::string& tokensPath);

/** Find file in \p files whose name equals \p fileName (case-insensitive). Uses file tree only, no filesystem. */
std::string FindFileByName(const std::vector<FileEntry>& files, const std::string& fileName);
/** Find file in \p files whose name equals or ends with \p suffix (e.g. tokens.txt). Case-insensitive. */
std::string FindFileEndingWith(const std::vector<FileEntry>& files, const std::string& suffix);

bool MatchesQuantization(const std::string& nameLower, const std::string& quant);

/**
 * The per-file quantization rule for a detector that filters a list instead of calling
 * ChooseBestModelFile: the indices of \p namesLower that carry the requested variant, or every index
 * when none does (fall back to the other variant). No detector filters by quantization anywhere
 * else; MatchesQuantization is only called from the helper.
 */
std::vector<size_t> PreferQuantizedIndices(
    const std::vector<std::string>& namesLower,
    const std::string& preferQuant
);

std::string ChooseBestModelFile(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& excludeTokens = {},
    const std::string& preferQuant = ""
);

std::string FindOnnxByToken(
    const std::vector<FileEntry>& files,
    const std::string& token,
    const std::string& preferQuant = ""
);

std::string FindOnnxByToken(
    const std::vector<FileEntry>& files,
    const std::string& token,
    const std::optional<bool>& preferInt8
);

std::string FindOnnxByAnyToken(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& tokens,
    const std::string& preferQuant = ""
);

std::string FindOnnxByAnyToken(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& tokens,
    const std::optional<bool>& preferInt8
);

/** Like FindOnnxByAnyToken but skips any file whose nameLower contains any of \p excludeInName. */
std::string FindOnnxByAnyTokenExcluding(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& tokens,
    const std::vector<std::string>& excludeInName,
    const std::string& preferQuant = ""
);

std::string FindOnnxByAnyTokenExcluding(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& tokens,
    const std::vector<std::string>& excludeInName,
    const std::optional<bool>& preferInt8
);

std::string FindLargestOnnx(
    const std::vector<FileEntry>& files
);

std::string FindLargestOnnxExcludingTokens(
    const std::vector<FileEntry>& files,
    const std::vector<std::string>& excludeTokens
);

/** Returns true if \p word appears in \p haystack as a standalone token (surrounded by separators: / - _ . space). */
bool ContainsWord(const std::string& haystack, const std::string& word);

/**
 * Find a directory with the given name anywhere under \p rootDir in the file tree.
 * Searches \p files for any path that starts with \p rootDir and contains "/dirName/".
 * Returns the full path to that directory (e.g. rootDir/inner/dirName) or empty if not found.
 * Used e.g. to find espeak-ng-data in modelDir or in modelDir/inner-model-dir/.
 */
std::string FindDirectoryUnderRoot(
    const std::vector<FileEntry>& files,
    const std::string& rootDir,
    const std::string& dirName
);

/** Lexicon file with optional language id for multi-lang TTS (e.g. Kokoro). */
struct LexiconCandidate {
    std::string path;       /**< Full path to the lexicon file */
    std::string languageId; /**< From filename: "default" for lexicon.txt, else e.g. "us-en", "zh" from lexicon-us-en.txt, lexicon-zh.txt */
};

/**
 * Find all lexicon files under \p rootDir: exact "lexicon.txt" and any "lexicon-*.txt".
 * Returns a list of LexiconCandidate (path + languageId), ordered: lexicon.txt first (as "default"),
 * then lexicon-*.txt alphabetically by language id. Used for multi-language Kokoro/Kitten TTS.
 */
std::vector<LexiconCandidate> FindLexiconCandidates(
    const std::vector<FileEntry>& files,
    const std::string& rootDir
);

/**
 * Pick lexicon path from detected candidates. When \p languageId is non-empty, returns the
 * matching candidate path or empty if not found. Otherwise returns the first sorted candidate.
 */
std::string ResolveLexiconPath(
    const std::vector<LexiconCandidate>& candidates,
    const std::string& languageId = ""
);

/**
 * True if `dir` contains vocab.json and merges.txt: listed in `files` (fixture / synthetic trees)
 * or present on disk. Used for Qwen3-ASR tokenizer directory detection.
 */
bool Qwen3TokenizerDirHasVocabAndMerges(
    const std::vector<FileEntry>& files,
    const std::string& dir
);

} // namespace model_detect
} // namespace sherpaonnx

#endif // SHERPA_ONNX_MODEL_DETECT_HELPER_H
