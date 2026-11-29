/**
 * Core ML execution-provider configuration shared by both layers: the
 * sherpa-onnx engines (through sherpa-onnx's `coreml:<config file>` provider
 * string) and the SDK's own ONNX Runtime sessions (ApplyOrtProvider).
 *
 * One option map per model set:
 * - `ModelFormat`: `MLProgram` on iOS 17+, `NeuralNetwork` below (on iOS 16
 *   Core ML aborts the process while loading some ML Programs); the caller's
 *   value wins.
 * - `MLComputeUnits`: `ALL`; the caller's value wins. `CPUAndNeuralEngine` needs
 *   iOS 16 and is replaced by `ALL` below.
 * - `ModelCacheDirectory`: `<cache root>/<fingerprint>` when the platform set a
 *   cache root. The fingerprint covers the model files (path, size, mtime), the
 *   ONNX Runtime version and the other options, because ONNX Runtime never
 *   invalidates a compiled model by itself.
 *
 * A caller may pass `coreml:<file>` (sherpa-onnx's format: `key=value` lines,
 * `#` comments). Its CoreML keys go into the map; its session keys
 * (`LogSeverityLevel`, `GraphOptimizationLevel`, `SessionConfig.<key>`, ...)
 * are kept for the session.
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
inline constexpr const char* kCoreMlComputeUnits = "MLComputeUnits";
inline constexpr const char* kCoreMlCacheDirectory = "ModelCacheDirectory";
inline constexpr const char* kCoreMlMlProgram = "MLProgram";
inline constexpr const char* kCoreMlNeuralNetwork = "NeuralNetwork";

/** Root for compiled Core ML models; the iOS bridge sets `<Caches>/sherpa-onnx/coreml`. Empty: no cache. */
void SetCoreMlCacheRoot(const std::string& dir);
std::string CoreMlCacheRoot();

/** OS major/minor used for the defaults. Apple builds read it once (sysctl); tests may override it. 0 = unknown. */
void SetCoreMlOsVersionForTesting(int major, int minor, const std::string& build = "test");
int CoreMlOsMajor();
/** "<product version> (<build>)", e.g. "16.0.2 (20A380)"; keys the failure markers. */
std::string CoreMlOsIdentity();

/**
 * The sherpa-onnx build that loads the models (version and git sha), set by the
 * platform layer; keys the failure markers with the OS identity, because the
 * same Core ML options can behave differently in another build. "" = unknown.
 */
void SetCoreMlRuntimeIdentity(const std::string& identity);
std::string CoreMlRuntimeIdentity();

/** First OS major whose default ladder starts with ML Program (below: NeuralNetwork, then cpu). */
inline constexpr int kCoreMlMlProgramFirstOsMajor = 17;

/** True for `coreml` and `coreml:<file>` (any case). */
bool IsCoreMlProvider(std::string_view provider);

/** Keys of one `coreml:<file>` request, split into CoreML EP keys and session keys. */
struct CoreMlRequest {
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
 * Expands model paths: a regular file stays, a directory contributes its
 * `*.onnx` files (two levels deep). Sorted, unique, missing paths dropped.
 */
std::vector<std::string> CollectModelFiles(const std::vector<std::string>& paths);

/** Hex fingerprint of the model files (path, size, mtime), `ort_version` and `options` (without the cache dir). */
std::string CoreMlFingerprint(const std::vector<std::string>& model_files,
                              const OrtOptionMap& options,
                              const std::string& ort_version);

/** Version string of the linked ONNX Runtime, "" when unknown. */
std::string OrtVersionString();

/**
 * The EP option map for `model_paths` (files or directories): defaults per OS
 * plus the caller's keys. With a cache root and no caller cache dir it adds
 * `ModelCacheDirectory=<root>/<fingerprint>` and creates that directory.
 */
OrtOptionMap BuildCoreMlOptions(const OrtOptionMap& caller_ep_options,
                                const std::vector<std::string>& model_paths);

/**
 * Writes `session_keys` and `options` as a sherpa-onnx provider config file
 * (`key=value` lines) into the option map's cache directory (else a temp
 * directory) and returns its path; "" when it cannot be written.
 */
std::string WriteCoreMlProviderConfig(const OrtOptionMap& session_keys, const OrtOptionMap& options);

/** What the Core ML cache directory of one engine holds. */
struct CoreMlCacheSummary {
  /** ONNX Runtime sessions (one cache key each). */
  int sessions = 0;
  /** Compiled Core ML partitions per model format. */
  int ml_program = 0;
  int neural_network = 0;
  /** ML Program partitions that never compiled (the session fell back). */
  int ml_program_failed = 0;
};

CoreMlCacheSummary SummarizeCoreMlCache(const std::string& dir);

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
 * Builds (and for the embedded model runs) a session with the Core ML option
 * map and a fresh cache directory under `scratch_dir`, which is removed again.
 * `model` empty: an embedded fp32 MatMul + Add + Relu model, checked against
 * cpu. Never throws.
 */
CoreMlProbeResult ProbeCoreMl(const std::vector<uint8_t>& model, const std::string& scratch_dir);

/** ONNX Runtime's execution providers of this binary (`GetAvailableProviders`); "" list = unknown. */
std::vector<std::string> OrtAvailableProviders();

/** Tests: replaces OrtAvailableProviders() until ClearOrtAvailableProvidersForTesting(). */
void SetOrtAvailableProvidersForTesting(const std::vector<std::string>& providers);
void ClearOrtAvailableProvidersForTesting();

/** Writes `content` to a temp file next to `path` and renames it over `path`. */
bool CoreMlWriteFileAtomically(const std::string& path, const std::string& content);

}  // namespace sherpa_onnx
