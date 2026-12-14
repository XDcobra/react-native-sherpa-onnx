#ifndef SHERPA_ONNX_QNN_BINARY_INFO_H
#define SHERPA_ONNX_QNN_BINARY_INFO_H

/**
 * What the Qualcomm QNN System API says about a context binary: the target SoC. Nothing here
 * parses the file's bytes. It maps the file with a private mapping (no copy; nothing is ever written to the file) and hands it to
 * QnnSystemContext_getBinaryInfo of `libQnnSystem.so` (the CPU-only part of the QNN runtime, no
 * DSP needed), through QnnSystemInterface_getProviders. When the library is not there (the app
 * ships none, iOS, a host build) the answer is a status and no SoC: nothing is guessed.
 *
 * Only QnnSystemContext_BinaryInfoV3 carries a SoC model (`socModel`, an id of Qnn_SocModel_t);
 * V1 and V2 state only a `socVersion` string, which this reader does not interpret.
 *
 * Never throws, never exits. The library is loaded through the SDK's one QNN loader
 * (sherpa_onnx::PinQnnLibrary, ort/QnnRuntime.h) and stays loaded. The SoC id is named through the
 * SDK's one SoC table (sherpa_onnx::FindQnnSocById). On iOS the library is not even tried (status
 * `platform`): the QNN runtime is Android only.
 *
 * The API used is QnnSystemContext_getBinaryInfo. QAIRT 2.43.1 marks it deprecated in favour of
 * QnnSystemContext_getMetadata; it stays because ONNX Runtime and sherpa-onnx use it and the
 * runtime the SDK targets (2.40) has it. Moving to getMetadata is a change of one call.
 */

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sherpaonnx {
namespace model_detect {

struct QnnBinaryInfo {
    // ok | platform | library_missing | symbol_missing | no_provider | unreadable_file | info_failed |
    // soc_not_in_binary_info
    std::string status = "library_missing";
    // One line of detail for a failure: dlerror(), or the QNN error code.
    std::string detail;
    std::optional<uint32_t> socModelId;  // Qnn_SocModel_t value, when status == "ok"
};

QnnBinaryInfo ReadQnnBinaryInfo(const std::string& path);

/** The same for several binaries, loading the library and the interface once. */
std::vector<QnnBinaryInfo> ReadQnnBinaryInfos(const std::vector<std::string>& paths);

/** What several binaries say together: one SoC id when every binary states the same. */
struct QnnBinariesTarget {
    /** "ok"; "mixed_soc" when the binaries disagree; else the first failure's status. */
    std::string status = "library_missing";
    std::string detail;
    std::optional<uint32_t> socModelId;  // when status == "ok"
};

/** ReadQnnBinaryInfos of `paths`, combined (the one rule of the pack info and the pre-check). */
QnnBinariesTarget ReadQnnBinariesTarget(const std::vector<std::string>& paths);

/** Test hook: the library to load instead of kQnnSystemLibrary (a stub, in host tests). "" restores it. */
void SetQnnSystemLibraryForTesting(const std::string& name);

}  // namespace model_detect
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_QNN_BINARY_INFO_H
