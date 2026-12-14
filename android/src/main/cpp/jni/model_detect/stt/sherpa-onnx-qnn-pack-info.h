#ifndef SHERPA_ONNX_QNN_PACK_INFO_H
#define SHERPA_ONNX_QNN_PACK_INFO_H

/**
 * Facts about a QNN context-binary pack that are read from its files, never from names:
 *
 * - the target SoC: a QNN HTP context binary starts with a fixed 16-byte magic and carries the
 *   SoC id (the same ids Qualcomm and upstream sherpa-onnx use: 57 = SM8650, ...) as a 32-bit
 *   little-endian integer at byte offset 0xBC. The layout is not documented by Qualcomm; it is
 *   verified against packs of five SoCs and three model families (see the host test). A file whose
 *   magic does not match, or whose SoC id is not in the table, yields nothing;
 * - the input window: the `info.txt` that the export workflows ship with a pack
 *   (`num_seconds=5s`, or `num_frames=100`). Packs without it (for example Whisper) have none.
 */

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {
namespace model_detect {

struct QnnSocEntry {
    uint32_t id;
    const char* soc;      // e.g. "SM8650"
    const char* htpArch;  // e.g. "V75"
};

/** The SoC with this QNN SoC id, or nullptr. */
const QnnSocEntry* FindQnnSocById(uint32_t id);

/** True when the bytes start like a QNN context binary (size >= 192 and the magic matches). */
bool IsQnnContextBinaryHeader(const uint8_t* data, size_t size);

/** The SoC id of a QNN context binary header (>= 192 bytes); false when it is not one. */
bool ParseQnnContextBinarySocId(const uint8_t* data, size_t size, uint32_t* soc_id);

/** Reads the first bytes of `path` and parses them. false when unreadable or not a context binary. */
bool ReadQnnContextBinarySocId(const std::string& path, uint32_t* soc_id);

struct QnnInfoTxt {
    std::optional<double> numSeconds;
    std::optional<int> numFrames;
};

/** `key=value` lines; `num_seconds=5s` / `num_seconds=5`, `num_frames=100`. */
QnnInfoTxt ParseQnnInfoTxt(const std::string& text);

struct QnnPackInfo {
    /** Context binaries in file-role order (model.bin; else encoder, predictor, decoder, joiner, rest). */
    std::vector<std::string> contextBinaries;
    std::optional<std::string> socModel;
    std::optional<std::string> htpArch;
    std::optional<double> inputWindowSec;
    std::optional<int> inputFrames;

    bool Found() const { return !contextBinaries.empty(); }
};

/**
 * `binaryCandidates`: `.bin` files of the pack directory. Keeps those with a context-binary
 * header. The SoC is reported only when every context binary names the same known SoC.
 * `infoTxtPath` may be empty or missing.
 */
QnnPackInfo ReadQnnPackInfo(const std::vector<std::string>& binaryCandidates, const std::string& infoTxtPath);

/** Strings for the bridges: socModel, htpArch, inputWindowSec, inputFrames, contextBinaries (',' joined). */
std::map<std::string, std::string> QnnPackInfoToMap(const QnnPackInfo& info);

}  // namespace model_detect
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_QNN_PACK_INFO_H
