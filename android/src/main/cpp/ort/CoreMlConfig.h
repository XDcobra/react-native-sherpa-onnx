/**
 * Core ML execution-provider configuration shared by both layers: the
 * sherpa-onnx engines (through sherpa-onnx's `coreml:<config file>` provider
 * string) and the SDK's own ONNX Runtime sessions (ApplyOrtProvider).
 *
 * - Plain `coreml` gets ONNX Runtime's defaults (NeuralNetwork, compute units
 *   `ALL`). The init fallback adds an ML Program step before it on iOS 17+
 *   (a config file with `ModelFormat=MLProgram` only).
 * - A caller's `coreml:<file>` (sherpa-onnx's format: `key=value` lines, `#`
 *   comments) is used as it is. Its Core ML keys go to the Core ML EP; its
 *   session keys (`LogSeverityLevel`, `GraphOptimizationLevel`,
 *   `SessionConfig.<key>`, ...) to the session. A `ModelCacheDirectory` in it
 *   is the caller's: ONNX Runtime reuses compiled models from there and never
 *   checks whether the model changed.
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
inline constexpr const char* kCoreMlMlProgram = "MLProgram";
inline constexpr const char* kCoreMlNeuralNetwork = "NeuralNetwork";

/** OS major/minor (Apple builds read it once with sysctl; tests may override it). 0 = unknown. */
void SetCoreMlOsVersionForTesting(int major, int minor);
int CoreMlOsMajor();

/**
 * First OS major whose plain `coreml` request starts with ML Program. Below it
 * (iOS 15.1 to 16) the init uses NeuralNetwork, then cpu: on iOS 16 Core ML can
 * abort the process while it loads an ML Program, which no fallback catches.
 */
inline constexpr int kCoreMlMlProgramFirstOsMajor = 17;

/** True for `coreml` and `coreml:<file>` (any case). */
bool IsCoreMlProvider(std::string_view provider);

/** Keys of one `coreml:<file>` request, split into CoreML EP keys and session keys. */
struct CoreMlRequest {
  /** The config file of `coreml:<file>` ("" for plain `coreml`). */
  std::string file;
  OrtOptionMap ep_options;
  OrtOptionMap session_keys;
  /** Set when the config file could not be read; the caller falls back to cpu. */
  std::string error;
};

/** Parses `coreml` / `coreml:<file>`. Not CoreML: empty request. */
CoreMlRequest ParseCoreMlRequest(std::string_view provider);

/** True for the keys sherpa-onnx consumes itself (session keys), false for EP keys. */
bool IsOrtSessionConfigKey(const std::string& key);

/**
 * Writes `keys` as a sherpa-onnx provider config file (`key=value` lines) into
 * the temp directory, one file per content, and returns its path; "" when it
 * cannot be written.
 */
std::string WriteCoreMlProviderConfig(const OrtOptionMap& keys);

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
 * Builds (and for the embedded model runs) a session with the first Core ML
 * step of a plain `coreml` request and a fresh cache directory under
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
