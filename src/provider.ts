import SherpaOnnx from './NativeSherpaOnnx';

/**
 * Execution-provider probes and related types. Import from `react-native-sherpa-onnx/provider`.
 */

/**
 * The execution provider an engine was created with, in the terms of the
 * `provider` option: the provider of the init step that won. Engines try the
 * requested provider first and fall back to `'cpu'` only when it cannot build
 * the engine (Core ML: ML Program from iOS 17, then NeuralNetwork, then cpu).
 * A run that fails later rejects with `<MODULE>_PROVIDER_FAILED`. A provider
 * ONNX Runtime does not list is `'cpu'`.
 * It does not say how many nodes run on the provider (ONNX Runtime may place
 * all of them on cpu); the `SherpaOnnx:ort` log has the placement.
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
 *
 * @throws {Error} `PROVIDER_COREML_PROBE_FAILED` — native Core ML probe failed.
 */
export function getCoreMlSupport(
  modelBase64?: string
): Promise<AccelerationSupport> {
  return SherpaOnnx.getCoreMlSupport(modelBase64);
}
