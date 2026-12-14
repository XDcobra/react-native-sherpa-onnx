/**
 * The shared execution-provider probe: ONE implementation for every provider on both
 * platforms (`getXnnpackSupport`, `getNnapiSupport`, `getCoreMlSupport`, `getQnnSupport`).
 * It uses ONNX Runtime's C++ API only; there is no ONNX Runtime Java bridge in it.
 *
 * A result has three answers:
 * - `provider_compiled`: ONNX Runtime lists the provider's EP in this binary.
 * - `has_accelerator`: the device has what the provider is for. NNAPI: a GPU or
 *   accelerator in the NNAPI device list (API 29+). QNN: the device is an eligible Qualcomm phone (QnnDeviceReason, ort/QnnRuntime.h;
 *   otherwise its reason is the result and no library is loaded) and the HTP backend can be created.
 *   XNNPACK: it is compiled (it is a CPU library). Core ML: the caller's answer
 *   (the Apple Neural Engine; ONNX Runtime cannot tell, `accelerator_hint`).
 * - `can_init`: all three of
 *     1. the pre-check passes (platform, OS version, the provider in ONNX Runtime's list,
 *        the options file; ort/ProviderLadder.h PrecheckProvider) and a session builds,
 *     2. the provider took at least one node of the model (ONNX Runtime's EP graph
 *        assignment info, the placement ONNX Runtime falls back from without telling), and
 *     3. the provider's output equals cpu's within a tolerance (both sessions run once on
 *        the same synthetic input).
 *   It is a device- and provider-level answer for ONE model (the built-in tiny model, or
 *   the caller's); it says nothing about runs of any other model or engine.
 *
 * The request entry is `<name>` or `<name>:<file>`, parsed by the same parser as an
 * engine's provider string (ort/CoreMlConfig.h), so a probe can test `coreml:<file>`.
 *
 * NNAPI and QNN: the probe pins libneuralnetworks.so / libQnnHtp.so (QNN: on an eligible device
 * only) before any session and never unloads them (ort/AcceleratorProbe.h).
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sherpa_onnx {

struct ProviderProbeRequest {
  /** `<name>` or `<name>:<file>`: the provider to probe. */
  std::string provider;
  /** The model whose session is probed. Empty: the built-in model (ProviderProbeModel()). */
  std::vector<uint8_t> model;
  /**
   * The same, as a view the caller keeps alive for the whole call (the Android bridge hands
   * the Java array's bytes over this way, without a native copy). Wins over `model` when set.
   */
  const uint8_t* model_view = nullptr;
  size_t model_view_size = 0;

  bool HasModel() const { return model_view != nullptr ? model_view_size > 0 : !model.empty(); }
  const uint8_t* ModelData() const { return model_view != nullptr ? model_view : model.data(); }
  size_t ModelSize() const { return model_view != nullptr ? model_view_size : model.size(); }
  /** The device's Android API level, for the NNAPI device list. 0: CurrentHostFacts(). */
  int android_api = 0;
  /**
   * `has_accelerator` for a provider whose accelerator native code cannot see (Core ML: the
   * Apple Neural Engine, known to the iOS bridge). -1: unknown (false).
   */
  int accelerator_hint = -1;
};

struct ProviderProbeResult {
  bool provider_compiled = false;
  bool has_accelerator = false;
  bool can_init = false;
  /**
   * Why `can_init` is false ("" when true): the pre-check reasons of an attempt
   * (`unknown_provider`, `platform`, `not_compiled`, `os_version`, `options_rejected`),
   * `create_failed`, `out_of_memory`, and for a built session `no_nodes` (the provider took
   * none), `placement_unknown` (ONNX Runtime cannot report the placement), `run_failed`
   * (the provider's run failed where cpu's worked), `output_mismatch`.
   */
  std::string reason;
  /** One line of detail for `reason` (at most 400 bytes); "". */
  std::string message;
  /** Details for logs and tests. */
  bool session_created = false;
  bool placement_known = false;
  size_t partitions = 0;
  size_t ep_nodes = 0;
  size_t total_nodes = 0;
  /** The outputs were compared with cpu's (false: the model could not be run on cpu here). */
  bool output_checked = false;
  bool output_matches = false;

  /** `{"providerCompiled":..,"hasAccelerator":..,"canInit":..,"reason":"..","message":".."}` (reason/message only when set). */
  std::string ToJson() const;
};

/**
 * Never throws: every error is a result with a `reason`. It runs the model it is given on the
 * provider, so a provider that aborts the process at run time on that model aborts the probe (and
 * the app); nothing can catch that. Peak memory is one load of the model plus its bytes (the cpu
 * baseline is destroyed before the provider's session is built). Results are not cached. Blocking:
 * run it off the UI thread.
 */
ProviderProbeResult ProbeProvider(const ProviderProbeRequest& request);

/**
 * The execution providers of this ONNX Runtime binary, with the lower-case names the `provider`
 * option takes (`cpu`, `xnnpack`, `nnapi`, `coreml`, `qnn`): ONNX Runtime's name without the
 * `ExecutionProvider` suffix, lower case. `cpu` is always in the list (also when ONNX Runtime's
 * own list is unknown). The same answer on both platforms (`getAvailableProviders`).
 */
std::vector<std::string> AvailableProviderNames();

/** The built-in probe model: `y = Relu(Gemm(x, W, B))`, float32 (1, 8). */
const std::vector<uint8_t>& ProviderProbeModel();

/**
 * Whether the provider's output `got` is cpu's `want` within the tolerance a reduced-precision
 * (fp16) accelerator needs. Integers (`exact`) must be equal. NaN matches NaN; infinities must be equal.
 */
bool ProbeValuesMatch(const std::vector<double>& want, const std::vector<double>& got, bool exact);

/** Tests: makes the probe treat the placement of a provider session as unknown (`placement_unknown`). */
void SetProbePlacementUnknownForTesting(bool unknown);

/** Tests: adds `offset` to every float the provider produces before it is compared (0 clears it). */
void SetProbeOutputOffsetForTesting(double offset);

}  // namespace sherpa_onnx
