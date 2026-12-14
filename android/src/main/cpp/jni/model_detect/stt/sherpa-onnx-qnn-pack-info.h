#ifndef SHERPA_ONNX_QNN_PACK_INFO_H
#define SHERPA_ONNX_QNN_PACK_INFO_H

/**
 * What the files of a QNN context-binary pack say about it.
 *
 * - The pack STRUCTURE needs no runtime: a folder is a context-binary pack when it holds `.bin`
 *   files with the role names the export workflows use (`model.bin`, or `encoder.bin`,
 *   `predictor.bin`, `decoder.bin`, `joiner.bin`), or an `info.txt` next to `.bin` files.
 * - The target SoC comes only from the QNN System API (sherpa-onnx-qnn-binary-info.h), through
 *   `libQnnSystem.so` of the QNN runtime the app ships. Without it `socModel` is absent and
 *   `binaryInfo` says why. The file's bytes are never interpreted here.
 * - The input window comes from the `info.txt` the export workflows ship with a pack
 *   (`num_seconds=5s`, or `num_frames=100`); packs without it (for example Whisper) have none.
 */

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {
namespace model_detect {

struct QnnInfoTxt {
    std::optional<double> numSeconds;
    std::optional<int> numFrames;
};

/** `key=value` lines; `num_seconds=5s` / `num_seconds=5`, `num_frames=100`. */
QnnInfoTxt ParseQnnInfoTxt(const std::string& text);

struct QnnPackInfo {
    /** Context binaries in file-role order (model.bin; else encoder, predictor, decoder, joiner, rest). */
    std::vector<std::string> contextBinaries;
    /** Name of the SoC (e.g. "SM8650") when every binary reports the same id of a SoC the SDK knows. */
    std::optional<std::string> socModel;
    /** HTP generation of `socModel` (the SDK's one SoC table, ort/QnnRuntime.h), e.g. "V75". */
    std::optional<std::string> htpArch;
    /** The raw Qnn_SocModel_t id the System API reported, when all binaries agree. */
    std::optional<uint32_t> socModelId;
    /** "ok", or why the System API gave no SoC (see QnnBinaryInfo::status; "mixed_soc" when binaries disagree). */
    std::string binaryInfo = "library_missing";
    /** One line of detail for a `binaryInfo` other than "ok" (dlerror, QNN error code). */
    std::string binaryInfoDetail;
    std::optional<double> inputWindowSec;
    std::optional<int> inputFrames;

    bool Found() const { return !contextBinaries.empty(); }
};

/**
 * `binaryCandidates`: `.bin` files of one folder. They are a pack when one has a role name, or
 * `infoTxtPath` exists. A path with a ',' is skipped (the bridge joins paths with it).
 * `infoTxtPath` may be empty or missing; at most 64 KiB of it are read.
 */
QnnPackInfo ReadQnnPackInfo(const std::vector<std::string>& binaryCandidates, const std::string& infoTxtPath);

/** Strings for the bridges: socModel, htpArch, socModelId, binaryInfo, binaryInfoDetail, inputWindowSec, inputFrames, contextBinaries (',' joined). */
std::map<std::string, std::string> QnnPackInfoToMap(const QnnPackInfo& info);

}  // namespace model_detect
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_QNN_PACK_INFO_H
