import SherpaOnnx from './NativeSherpaOnnx';

/**
 * Execution-provider probes and related types. Import from `react-native-sherpa-onnx/provider`.
 */

/**
 * The execution provider an engine runs on after init, in the terms of the
 * `provider` option. Engines try the requested provider first and fall back to
 * `'cpu'` when it cannot build the engine or fails a short warm-up run (Core ML:
 * ML Program, then NeuralNetwork, then cpu). A Core ML engine that compiled no
 * part of its graph reports `'cpu'`.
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
