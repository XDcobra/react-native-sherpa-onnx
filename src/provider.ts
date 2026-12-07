import SherpaOnnx from './NativeSherpaOnnx';
import { sdkError } from './sdkError';

/**
 * Execution-provider probes and related types. Import from `react-native-sherpa-onnx/provider`.
 */

/**
 * What to try at create time, for the `provider` option of every `create*` function and of
 * accurate alignment: one provider string, or a list tried in order. The default is `'cpu'`.
 *
 * - A string is exactly ONE attempt. If it cannot create the engine, the create call rejects.
 * - A list is tried in order; the first attempt that creates the engine wins. The attempts
 *   after it are not tried.
 * - Nothing is added: there is no implicit `'cpu'` behind a string or at the end of a list,
 *   and no entry is replaced by another one. To fall back to cpu, put `'cpu'` last.
 *
 * An entry is a provider name, optionally with the path of a provider config file:
 * `'cpu'`, `'xnnpack'`, `'nnapi'`, `'coreml'`, `'qnn'`, or `'<name>:<config file>'`. The file
 * is sherpa-onnx's `key=value` format (`#` comments). Provider keys go to the execution
 * provider (Core ML: `ModelFormat`, `MLComputeUnits`, `ModelCacheDirectory`, ...; NNAPI:
 * `NNAPI_FLAG_USE_FP16`, `NNAPI_FLAG_USE_NCHW`, `NNAPI_FLAG_CPU_DISABLED`,
 * `NNAPI_FLAG_CPU_ONLY`; XNNPACK: `intra_op_num_threads`), session keys
 * (`SessionConfig.<key>`, `LogSeverityLevel`, `GraphOptimizationLevel`, ...) to the
 * session. One parser reads every provider's file.
 *
 * Plain `'coreml'` is ONNX Runtime's default (NeuralNetwork format, compute units `ALL`) on
 * every iOS version; the SDK does not pick a format for you. To try ML Program first, pass
 * `['coreml:<file with ModelFormat=MLProgram>', 'coreml', 'cpu']`.
 *
 * Before an attempt is built the SDK checks it (platform, OS version, ONNX Runtime's list,
 * the sherpa-onnx build, a scratch append of the file's keys). An attempt that cannot work
 * here is reported as `unavailable` or `failed` without building anything.
 *
 * Keys of `'<name>:<file>'` reach ONNX Runtime in the SDK's own sessions (OCR, alignment,
 * speaker diarization, Sortformer) on every build. For sherpa-onnx engines they need a
 * sherpa-onnx prebuilt that forwards them (Core ML keys: the provider-options change;
 * NNAPI and XNNPACK keys: a later one). Until then those engines run the provider with its
 * defaults, and the SDK logs that once.
 */
export type ProviderRequest = string | readonly string[];

/** How one attempt ended. */
export type ProviderAttemptOutcome = 'created' | 'unavailable' | 'failed';

/**
 * Why an attempt did not create the engine. Absent when it was `created`.
 * - `'unknown_provider'`: no engine knows the provider name.
 * - `'platform'`: the provider is not for this platform (Core ML on Android, NNAPI on iOS).
 * - `'not_compiled'`: ONNX Runtime, or the sherpa-onnx build the SDK links, lacks the provider.
 * - `'os_version'`: the OS is too old (NNAPI below Android API 27, Core ML below iOS 15.1).
 * - `'options_rejected'`: the config file could not be read, or ONNX Runtime rejected its keys.
 * - `'create_failed'`: building the engine threw or returned nothing.
 * - `'out_of_memory'`: the process ran out of memory. It ends the list.
 */
export type ProviderAttemptReason =
  | 'unknown_provider'
  | 'platform'
  | 'not_compiled'
  | 'os_version'
  | 'options_rejected'
  | 'create_failed'
  | 'out_of_memory';

/** One attempt of the create call, in the order they were tried. */
export interface ProviderAttempt {
  /** The entry as passed, including `':<file>'`. */
  provider: string;
  /**
   * The model the attempt built, only for an engine made of several models, each with
   * its own attempts (offline diarization: `'segmentation'`, `'embedding'`). Absent for
   * an engine with one model.
   */
  model?: string;
  outcome: ProviderAttemptOutcome;
  reason?: ProviderAttemptReason;
  /** One line from ONNX Runtime or the SDK, at most 400 characters. */
  message?: string;
  /** Time spent on this attempt (check and build), in milliseconds. */
  durationMs: number;
}

/**
 * An ONNX Runtime execution provider, in the terms of the `provider` option of every
 * engine; also what an engine reports as `executionProvider`: the bare name of the attempt
 * that created it (`'coreml'` for `'coreml:<file>'`). See `ProviderRequest`.
 *
 * It does not say how many nodes run on the provider (ONNX Runtime may place all of them
 * on cpu); the `SherpaOnnx:ort` log has the placement of the SDK's own sessions.
 */
export type ExecutionProvider =
  | 'cpu'
  | 'coreml'
  | 'xnnpack'
  | 'nnapi'
  | 'qnn'
  | (string & {});

/**
 * Error code of an invalid `provider` option (an empty string, an empty list, an entry that
 * is not a non-empty single-line string).
 */
export const PROVIDER_INVALID_REQUEST = 'PROVIDER_INVALID_REQUEST';

/**
 * @internal the native form of a `provider` option: the entries joined by a newline
 * (a string is one entry). `undefined` is the default, `'cpu'`. Rejects an invalid request
 * with `PROVIDER_INVALID_REQUEST`; it never adds an entry.
 */
export function encodeProviderRequest(
  provider: ProviderRequest | undefined
): string {
  if (provider === undefined) return 'cpu';
  let entries: readonly unknown[];
  if (typeof provider === 'string') {
    entries = [provider];
  } else if (Array.isArray(provider)) {
    entries = provider;
  } else {
    throw sdkError(
      PROVIDER_INVALID_REQUEST,
      'provider must be a string or a list of strings.'
    );
  }
  if (entries.length === 0) {
    throw sdkError(
      PROVIDER_INVALID_REQUEST,
      "provider must not be an empty list; pass ['cpu'] for cpu."
    );
  }
  const out: string[] = [];
  for (const entry of entries) {
    const text = typeof entry === 'string' ? entry.trim() : '';
    if (text.length === 0 || /[\r\n]/.test(text)) {
      throw sdkError(
        PROVIDER_INVALID_REQUEST,
        'every provider entry must be a non-empty single-line string.'
      );
    }
    out.push(text);
  }
  return out.join('\n');
}

/** @internal `executionProvider` of a native init result; `'cpu'` when absent. */
export function executionProviderOf(
  raw: { executionProvider?: string | null } | null | undefined
): ExecutionProvider {
  const p = raw?.executionProvider;
  return typeof p === 'string' && p.length > 0 ? p : 'cpu';
}

/** @internal `providerAttempts` of a native init result (empty when absent). */
export function providerAttemptsOf(
  raw: object | null | undefined
): readonly ProviderAttempt[] {
  const list = (raw as { providerAttempts?: unknown } | null | undefined)
    ?.providerAttempts;
  if (!Array.isArray(list)) return [];
  const out: ProviderAttempt[] = [];
  for (const item of list) {
    if (item == null || typeof item !== 'object') continue;
    const a = item as Record<string, unknown>;
    if (typeof a.provider !== 'string' || typeof a.outcome !== 'string') {
      continue;
    }
    const attempt: ProviderAttempt = {
      provider: a.provider,
      outcome: a.outcome as ProviderAttemptOutcome,
      durationMs: typeof a.durationMs === 'number' ? a.durationMs : 0,
    };
    if (typeof a.model === 'string' && a.model.length > 0) {
      attempt.model = a.model;
    }
    if (typeof a.reason === 'string' && a.reason.length > 0) {
      attempt.reason = a.reason as ProviderAttemptReason;
    }
    if (typeof a.message === 'string' && a.message.length > 0) {
      attempt.message = a.message;
    }
    out.push(attempt);
  }
  return out;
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
 * - `canInit`: a session with plain `provider: 'coreml'` (ONNX Runtime's defaults)
 *   built and Core ML compiled the model (`modelBase64`, or an embedded test model
 *   whose output is checked against cpu). It is a device-level answer and never
 *   covers runs. See `ProviderRequest`.
 *
 * @throws {Error} `PROVIDER_COREML_PROBE_FAILED` — native Core ML probe failed.
 */
export function getCoreMlSupport(
  modelBase64?: string
): Promise<AccelerationSupport> {
  return SherpaOnnx.getCoreMlSupport(modelBase64);
}
