import SherpaOnnx from './NativeSherpaOnnx';

/**
 * Execution-provider probes and related types. Import from `react-native-sherpa-onnx/provider`.
 */

/**
 * An ONNX Runtime execution provider, in the terms of the `provider` option of
 * every engine; also what an engine reports as `executionProvider`.
 *
 * Init steps for `provider`. An engine moves to the next step only when a step
 * cannot build it (ONNX Runtime rejects the options, or creation fails); a run
 * that fails later rejects with `<MODULE>_PROVIDER_FAILED`.
 * - `'coreml'` on iOS 17+: Core ML with ML Program first, then Core ML with
 *   NeuralNetwork, then `'cpu'`.
 * - `'coreml'` below iOS 17 (the SDK supports iOS 15.1+): Core ML with
 *   NeuralNetwork, then `'cpu'`; the SDK does not try ML Program there.
 * - `'coreml:<file>'` (sherpa-onnx's `key=value` provider config), on every
 *   iOS version: the file is the one Core ML step, used as it is (its
 *   `ModelFormat` decides the format; without one, NeuralNetwork), then
 *   `'cpu'`. A `ModelCacheDirectory` in it keeps compiled models across
 *   launches; invalidating and deleting it is the caller's job.
 *   `MLComputeUnits` in the file picks Core ML's compute units. The SDK does
 *   not set it, so the default `ALL` applies:
 *   - `ALL`: CPU, GPU and Neural Engine; Core ML chooses (the default).
 *   - `CPUAndGPU`
 *   - `CPUOnly`
 *   - `CPUAndNeuralEngine`: iOS 16+ only; ONNX Runtime rejects it on a device
 *     without a Neural Engine.
 * - `'cpu'`, `'xnnpack'`, `'nnapi'`, `'qnn'`: one step, as requested.
 * A provider ONNX Runtime does not list is planned and reported as `'cpu'`.
 *
 * As `executionProvider` it is the provider of the step that won. It does not
 * say how many nodes run on the provider (ONNX Runtime may place all of them
 * on cpu); the `SherpaOnnx:ort` log has the placement.
 */
export type ExecutionProvider =
  | 'cpu'
  | 'coreml'
  | 'xnnpack'
  | 'nnapi'
  | 'qnn'
  | (string & {});

/** @internal `executionProvider` of a native init result; `'cpu'` when absent. */
export function executionProviderOf(
  raw: { executionProvider?: string | null } | null | undefined
): ExecutionProvider {
  const p = raw?.executionProvider;
  return typeof p === 'string' && p.length > 0 ? p : 'cpu';
}

/** Unified shape for all acceleration backends (QNN, NNAPI, XNNPACK, Core ML). */
export type AccelerationSupport = {
  providerCompiled: boolean;
  hasAccelerator: boolean;
  canInit: boolean;
};

/**
 * Probe QNN (Qualcomm HTP) support on this device.
 *
 * @throws {Error} `PROVIDER_QNN_PROBE_FAILED` — native QNN probe failed.
 */
export function getQnnSupport(
  modelBase64?: string
): Promise<AccelerationSupport> {
  return SherpaOnnx.getQnnSupport(modelBase64);
}

export type DeviceQnnSocResult = {
  soc: string | null;
  isSupported: boolean;
};

export function getDeviceQnnSoc(): Promise<DeviceQnnSocResult> {
  return SherpaOnnx.getDeviceQnnSoc();
}

/**
 * List ONNX Runtime execution providers compiled into this binary.
 *
 * @throws {Error} `PROVIDER_LIST_FAILED` — native provider list failed.
 */
export function getAvailableProviders(): Promise<string[]> {
  return SherpaOnnx.getAvailableProviders();
}

/**
 * Probe NNAPI support on this device.
 *
 * @throws {Error} `PROVIDER_NNAPI_PROBE_FAILED` — native NNAPI probe failed.
 */
export function getNnapiSupport(
  modelBase64?: string
): Promise<AccelerationSupport> {
  return SherpaOnnx.getNnapiSupport(modelBase64);
}

/**
 * Probe XNNPACK support on this device.
 *
 * @throws {Error} `PROVIDER_XNNPACK_PROBE_FAILED` — native XNNPACK probe failed.
 */
export function getXnnpackSupport(
  modelBase64?: string
): Promise<AccelerationSupport> {
  return SherpaOnnx.getXnnpackSupport(modelBase64);
}

/**
 * Probe Core ML support on this device.
 * - `providerCompiled`: ONNX Runtime lists the Core ML execution provider.
 * - `hasAccelerator`: the device has an Apple Neural Engine (false on the Simulator).
 * - `canInit`: a session with the first Core ML step of `provider: 'coreml'` on
 *   this iOS version (ML Program on iOS 17+, NeuralNetwork below iOS 17) built
 *   and Core ML compiled the model (`modelBase64`, or an embedded test model
 *   whose output is checked against cpu). See `ExecutionProvider`.
 *
 * @throws {Error} `PROVIDER_COREML_PROBE_FAILED` — native Core ML probe failed.
 */
export function getCoreMlSupport(
  modelBase64?: string
): Promise<AccelerationSupport> {
  return SherpaOnnx.getCoreMlSupport(modelBase64);
}
