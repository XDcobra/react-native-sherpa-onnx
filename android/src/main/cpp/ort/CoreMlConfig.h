/**
 * Execution-provider requests, shared by both layers: the sherpa-onnx engines
 * (through the provider string they take) and the SDK's own ONNX Runtime
 * sessions (ApplyOrtProvider).
 *
 * One request entry is `<name>` or `<name>:<config file>`. The file is
 * sherpa-onnx's format (`key=value` lines, `#` comments). ONE parser reads it for
 * every provider (ParseProviderSpec): provider keys go to the execution provider,
 * session keys (`LogSeverityLevel`, `GraphOptimizationLevel`,
 * `SessionConfig.<key>`, ...) to the session.
 *
 * - `coreml`: ONNX Runtime's defaults (NeuralNetwork, compute units `ALL`) on
 *   every iOS version. `ModelFormat`, `MLComputeUnits`, `ModelCacheDirectory`
 *   ... come from the file. A `ModelCacheDirectory` is the caller's: ONNX Runtime
 *   reuses compiled models from there and never checks whether the model changed.
 * - `nnapi`: `NNAPI_FLAG_USE_FP16`, `NNAPI_FLAG_USE_NCHW`,
 *   `NNAPI_FLAG_CPU_DISABLED`, `NNAPI_FLAG_CPU_ONLY` (`1` / `true` sets a flag).
 * - `xnnpack`: the XNNPACK provider options (`intra_op_num_threads`).
 * - `qnn`: the QNN provider options (`backend_path`, ...); only the parsing is
 *   shared, the SDK adds no QNN behaviour.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace sherpa_onnx {

using OrtOptionMap = std::map<std::string, std::string>;

inline constexpr const char* kCoreMlModelFormat = "ModelFormat";
inline constexpr const char* kCoreMlCacheDirectory = "ModelCacheDirectory";
inline constexpr const char* kCoreMlComputeUnits = "MLComputeUnits";
inline constexpr const char* kCoreMlMlProgram = "MLProgram";
inline constexpr const char* kCoreMlNeuralNetwork = "NeuralNetwork";

/** Where the SDK runs. The execution providers differ per platform. */
enum class HostPlatform { kAndroid, kIos, kMacos, kOther };

/** Facts about the device the pre-check reads. 0 = unknown. */
struct HostFacts {
  HostPlatform platform = HostPlatform::kOther;
  /** Android: the device's API level (`android_get_device_api_level`). */
  int android_api = 0;
  /** iOS / macOS: the OS version. */
  int os_major = 0;
  int os_minor = 0;
};

/** The running device. Read once; tests may override it. */
HostFacts CurrentHostFacts();
void SetHostFactsForTesting(const HostFacts& facts);
void ClearHostFactsForTesting();

/** NNAPI needs Android 8.1 (API 27); ONNX Runtime reports no nodes below it. */
inline constexpr int kNnapiMinAndroidApi = 27;
/** The SDK's own floor for Core ML (ONNX Runtime's CoreML needs iOS 15.1). */
inline constexpr int kCoreMlMinIosMajor = 15;
inline constexpr int kCoreMlMinIosMinor = 1;
/** `MLComputeUnits=CPUAndNeuralEngine` is Core ML API of iOS 16. */
inline constexpr int kCoreMlNeuralEngineUnitsIosMajor = 16;

/** One request entry, split: `coreml:<file>` -> name `coreml`, the file's keys. */
struct ProviderSpec {
  /** Lower case, trimmed, without the `:<file>`; "cpu" for an empty entry. */
  std::string name;
  /** The entry as the caller passed it (trimmed). */
  std::string raw;
  /** The config file of `<name>:<file>` ("" without one). */
  std::string file;
  /** Provider keys (everything that is not a session key). */
  OrtOptionMap ep_options;
  OrtOptionMap session_keys;
  /** Set when the config file could not be read. */
  std::string error;
};

/** Parses one request entry. The only parser of `<name>:<file>`. */
ProviderSpec ParseProviderSpec(std::string_view provider);

/**
 * Splits the encoded request the JS layer hands to native code: the list's
 * entries joined by '\n' (a string request has no newline). Empty entries are
 * dropped; nothing left: `cpu` (the default). Never adds an entry.
 */
std::vector<std::string> SplitProviderRequest(std::string_view encoded);

/** True for the keys sherpa-onnx consumes itself (session keys), false for EP keys. */
bool IsOrtSessionConfigKey(const std::string& key);

/** Result of the Core ML session probe (getCoreMlSupport().canInit). */
struct CoreMlProbeResult {
  bool provider_compiled = false;
  bool session_created = false;
  /** A compiled Core ML model appeared in the probe's cache directory. */
  bool compiled = false;
  /** The embedded model ran (a caller's model is only built). */
  bool ran = false;
  /** The probe's output matched cpu (embedded model only). */
  bool output_matches = false;
  std::string format;
  std::string error;
  bool can_init() const {
    return provider_compiled && session_created && compiled && (!ran || output_matches);
  }
};

/**
 * Builds (and for the embedded model runs) a session with a plain `coreml`
 * request (ONNX Runtime's defaults) and a fresh cache directory under
 * `scratch_dir`, which is removed again. `model` empty: an embedded fp32
 * MatMul + Add + Relu model, checked against cpu. Never throws.
 */
CoreMlProbeResult ProbeCoreMl(const std::vector<uint8_t>& model, const std::string& scratch_dir);

/** ONNX Runtime's execution providers of this binary (`GetAvailableProviders`); "" list = unknown. */
std::vector<std::string> OrtAvailableProviders();

/** Tests: replaces OrtAvailableProviders() until ClearOrtAvailableProvidersForTesting(). */
void SetOrtAvailableProvidersForTesting(const std::vector<std::string>& providers);
void ClearOrtAvailableProvidersForTesting();

}  // namespace sherpa_onnx
