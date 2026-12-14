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

#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-model-detect.h"

namespace sherpaonnx {
namespace model_detect {

struct QnnInfoTxt {
    std::optional<double> numSeconds;
    std::optional<int> numFrames;
    /**
     * The pack is a streaming model: the export workflows of streaming packs write its chunk size
     * (`chunk_size=32`, `chunk_size=160ms`, `chunk_size_ms=160ms`) instead of an input window.
     */
    bool streaming = false;
    /** The chunk size when it is stated in milliseconds. */
    std::optional<int> chunkMs;
};

/** `key=value` lines; `num_seconds=5s` / `num_seconds=5`, `num_frames=100`, `chunk_size=...`, `chunk_size_ms=...`. */
QnnInfoTxt ParseQnnInfoTxt(const std::string& text);

/**
 * The info.txt in the folder of a context binary (the pack's), parsed; empty when there is none.
 * Detection, the custom init and the engines read a pack's facts through this one function.
 */
QnnInfoTxt ReadQnnInfoTxtNextTo(const std::string& contextBinary);

/**
 * The encoder chunk T in feature frames (10 ms each) of a streaming QNN pack, from the info.txt
 * next to its encoder: chunkMs / 10; 0 when info.txt states no chunk in milliseconds. The tail
 * padding of a streaming session uses it (sherpa-onnx-online-stt-tail-padding.h).
 */
int32_t QnnStreamingChunkFrames(const std::string& encoderContextBinary);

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
    /** The pack folder has an info.txt. */
    bool hasInfoTxt = false;
    /** info.txt states a chunk size: a streaming pack (QnnInfoTxt::streaming). */
    bool streaming = false;
    /** The chunk size in milliseconds, when info.txt states it so. */
    std::optional<int> chunkMs;

    bool Found() const { return !contextBinaries.empty(); }
};

/**
 * `binaryCandidates`: `.bin` files of one folder. They are a pack when one has a role name, or
 * `infoTxtPath` exists. A path with a ',' is skipped (the bridge joins paths with it).
 * `infoTxtPath` may be empty or missing; at most 64 KiB of it are read.
 */
QnnPackInfo ReadQnnPackInfo(const std::vector<std::string>& binaryCandidates, const std::string& infoTxtPath);

/**
 * The QNN pack of a model directory: the `.bin` files of the directory itself, or (as an archive
 * that unpacks into one folder gives) of exactly one directory directly below it. Not Found() when
 * there is none, or more than one below.
 */
QnnPackInfo FindQnnPack(const std::vector<FileEntry>& files, const std::string& modelDir);

/** The pack's context binaries by role, from their file names (model.bin, encoder.bin, ...). */
SttQnnPaths QnnPackRolePaths(const QnnPackInfo& info);

/** Strings for the bridges: socModel, htpArch, socModelId, binaryInfo, binaryInfoDetail, inputWindowSec, inputFrames, streaming, chunkMs, contextBinaries (',' joined). */
std::map<std::string, std::string> QnnPackInfoToMap(const QnnPackInfo& info);

}  // namespace model_detect
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_QNN_PACK_INFO_H
