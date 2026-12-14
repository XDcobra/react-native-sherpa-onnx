#ifndef SHERPA_ONNX_QNN_BINARY_INFO_H
#define SHERPA_ONNX_QNN_BINARY_INFO_H

/**
 * What the Qualcomm QNN System API says about a context binary: the target SoC. Nothing here
 * parses the file's bytes. It maps the file read-only (no copy) and hands it to
 * QnnSystemContext_getBinaryInfo of `libQnnSystem.so` (the CPU-only part of the QNN runtime, no
 * DSP needed), through QnnSystemInterface_getProviders. When the library is not there (the app
 * ships none, iOS, a host build) the answer is a status and no SoC: nothing is guessed.
 *
 * Only QnnSystemContext_BinaryInfoV3 carries a SoC model (`socModel`, an id of Qnn_SocModel_t);
 * V1 and V2 state only a `socVersion` string, which this reader does not interpret.
 *
 * Never throws, never exits. The library is loaded once and stays loaded.
 */

#include <cstdint>
#include <optional>
#include <string>

namespace sherpaonnx {
namespace model_detect {

struct QnnBinaryInfo {
    // ok | library_missing | symbol_missing | no_provider | unreadable_file | info_failed |
    // soc_not_in_binary_info
    std::string status = "library_missing";
    std::optional<uint32_t> socModelId;  // Qnn_SocModel_t value, when status == "ok"
};

/** The name of an id of Qnn_SocModel_t for the SoCs the SDK knows (QAIRT 2.43.1 QnnTypes.h); nullptr otherwise. */
const char* QnnSocModelName(uint32_t id);

QnnBinaryInfo ReadQnnBinaryInfo(const std::string& path);

/** Test hook: the library to load instead of "libQnnSystem.so" (a stub, in host tests). "" restores it. */
void SetQnnSystemLibraryForTesting(const std::string& name);

}  // namespace model_detect
}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_QNN_BINARY_INFO_H
