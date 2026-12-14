import { ProviderErrorCode } from './errors/commonErrorCodes';
import SherpaOnnx from './NativeSherpaOnnx';
import { isProviderFailedCode, sdkError, type SdkError } from './sdkError';

export {
  evaluateQnnDevice,
  type QnnDeviceFacts,
  type QnnDeviceInfo,
  type QnnDeviceReason,
  type QnnHtpArch,
} from './qnn/qnnDevice';
export {
  getQnnDeviceInfo,
  prepareQnnRuntime,
  probeQnnRuntime,
  type QnnPrepareOptions,
  type QnnPrepareStatus,
  type QnnProbeReason,
  type QnnRuntimeReason,
  type QnnRuntimeStatus,
} from './qnn/qnnNative';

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
 * a scratch append of the file's keys). An attempt that cannot work
 * here is reported as `unavailable` or `failed` without building anything.
 *
 * Keys of `'<name>:<file>'` reach ONNX Runtime in the SDK's own sessions (OCR, alignment,
 * speaker diarization, Sortformer) and in the sherpa-onnx engines (the sherpa-onnx prebuilts
 * of the SDK forward them). The exception is `qnn`: the speech recognizers run QNN context
 * binaries through sherpa-onnx's own QNN code, and their `'qnn:<file>'` takes one key,
 * `htp_perf_mode` (`1` pins the HTP to its maximum clocks while the engine lives). A QNN pack
 * runs only with `'qnn'`: pass `['qnn']`, not `['qnn', 'cpu']` (the cpu attempt on the same
 * files ends `model_mismatch`; its CPU sibling is another model).
 */
export type ProviderRequest = string | readonly string[];

/** How one attempt ended. */
export type ProviderAttemptOutcome = 'created' | 'unavailable' | 'failed';

/**
 * Why an attempt did not create the engine. Absent when it was `created`.
 * - `'unknown_provider'`: no engine knows the provider name.
 * - `'platform'`: the provider is not for this platform (Core ML on Android, NNAPI on iOS).
 * - `'not_compiled'`: ONNX Runtime lacks the provider, or the engine has no implementation for it (`qnn` outside the sherpa-onnx speech recognizers).
 * - `'runtime_missing'`: `qnn` on a device whose SoC could run the model, but the QNN runtime
 *   libraries (`libQnnHtp.so`, `libQnnSystem.so`) are not in the app or not usable.
 * - `'os_version'`: the OS is too old (NNAPI below Android API 27, Core ML below iOS 15.1).
 * - `'options_rejected'`: the config file could not be read, or ONNX Runtime rejected its keys
 *   (for `qnn` in a speech recognizer: any key but `htp_perf_mode`, or a value other than
 *   `0`, `1`, `true`, `false`).
 * - `'model_mismatch'`: the model files cannot run on this provider here, read from the files:
 *   QNN context binaries with a provider other than `qnn`, `qnn` with ONNX files, or QNN context
 *   binaries for another SoC than the device's (or for a device without a Qualcomm SoC of the
 *   SDK's table, or binaries whose SoC cannot be verified).
 * - `'create_failed'`: building the engine threw or returned nothing.
 * - `'out_of_memory'`: the process ran out of memory. It ends the list.
 */
export type ProviderAttemptReason =
  | 'unknown_provider'
  | 'platform'
  | 'not_compiled'
  | 'runtime_missing'
  | 'os_version'
  | 'options_rejected'
  | 'model_mismatch'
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
export const PROVIDER_INVALID_REQUEST = ProviderErrorCode.INVALID_REQUEST;

/**
 * @internal `<name>:file:///a/b.cfg` becomes `<name>:/a/b.cfg` (percent-escapes decoded),
 * so the file APIs' URIs work; any other entry is returned as it is. Native code does
 * the same (`NormalizeProviderEntry`), because the sherpa-onnx engines read the path.
 * A path that decodes to a control character (`%0A`, `%00`) is rejected with
 * `PROVIDER_INVALID_REQUEST`: one entry must stay one attempt and one path.
 */
export function normalizeProviderEntry(entry: string): string {
  const colon = entry.indexOf(':');
  if (colon < 0) return entry;
  const file = entry.slice(colon + 1).trim();
  if (!/^file:\/\//i.test(file)) return entry;
  let path = file.slice('file://'.length).replace(/^localhost(?=\/)/i, '');
  try {
    path = decodeURIComponent(path);
  } catch {
    // keep the text as it is; native code then reports the file as unreadable
  }
  // eslint-disable-next-line no-control-regex
  if (/[\u0000-\u001f\u007f]/.test(path)) {
    throw sdkError(
      PROVIDER_INVALID_REQUEST,
      'a file URI must not decode to a control character.'
    );
  }
  return `${entry.slice(0, colon + 1)}${path}`;
}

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
    out.push(normalizeProviderEntry(text));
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

/**
 * @internal an {@link SdkError} for an init that failed in JavaScript or in a native result
 * (`success: false`): `userInfo.attempts` is always an array (the attempts of `raw`, empty
 * when the call failed before the first one), and a `<MODULE>_PROVIDER_FAILED` carries
 * `provider` (the last attempt) and `phase: 'init'`, like the native rejections.
 */
export function sdkInitError(
  code: string,
  message: string,
  raw?: object | null
): SdkError {
  const err = sdkError(code, message);
  const attempts = providerAttemptsOf(raw);
  err.userInfo = { attempts };
  if (isProviderFailedCode(code)) {
    err.userInfo.provider =
      attempts[attempts.length - 1]?.provider ?? 'unknown';
    err.userInfo.phase = 'init';
  }
  return err;
}

/**
 * Why `canInit` is false. Absent when it is true.
 * - `'unknown_provider'`, `'platform'`, `'not_compiled'`, `'os_version'`, `'options_rejected'`:
 *   the pre-check of the provider, as in `ProviderAttemptReason` (NNAPI below Android API 27 is
 *   `'os_version'`).
 * - `'create_failed'`: the session could not be built (or the model could not be read).
 * - `'out_of_memory'`: the process ran out of memory building the session.
 * - `'soc_unknown'`, `'not_qualcomm'`, `'unsupported_soc'`: QNN only, the reasons of
 *   `getQnnDeviceInfo` (the device is judged before any QNN library is loaded).
 * - `'no_nodes'`: the session built, but the provider took no node of the model (ONNX Runtime
 *   ran everything on cpu).
 * - `'placement_unknown'`: the session built, but this ONNX Runtime cannot say which provider
 *   took the nodes.
 * - `'run_failed'`: the provider's run of the probe input failed where cpu's worked.
 * - `'output_mismatch'`: the provider's output differs from cpu's beyond a tolerance for
 *   reduced precision.
 */
export type AccelerationProbeReason =
  | ProviderAttemptReason
  | 'soc_unknown'
  | 'not_qualcomm'
  | 'unsupported_soc'
  | 'no_nodes'
  | 'placement_unknown'
  | 'run_failed'
  | 'output_mismatch';

/**
 * Result of every `get*Support` probe (QNN, NNAPI, XNNPACK, Core ML), from one shared native
 * probe on both platforms.
 *
 * `canInit` is a device- and execution-provider-level answer about ONE model: the probed one
 * (`modelBase64`, or the probe's tiny built-in model). It is true when all three hold: a
 * session with the provider builds, the provider took at least one node of the model, and its
 * output equals cpu's within a tolerance on a synthetic input. It never covers runs of your
 * engines (other models, shapes or inputs can still fail or fall back), so an engine's
 * `providerAttempts` and its run errors remain the truth for that engine.
 *
 * The probe runs the model it is given once on cpu and once on the provider. A provider that
 * aborts the process at run time on that model aborts the app inside the call (not catchable).
 * The SDK does not cache results (cache them in your app); each call builds the model again,
 * and Core ML compiles it each time. Peak memory is one load of the model plus its bytes.
 * An undecodable `modelBase64` rejects with `PROVIDER_<NAME>_PROBE_FAILED` on both platforms.
 */
export type AccelerationSupport = {
  /** ONNX Runtime lists the provider in this binary. */
  providerCompiled: boolean;
  /**
   * The device has hardware for the provider: NNAPI a GPU or accelerator device (Android 10+;
   * false below), QNN a Hexagon backend that can be created, Core ML a Neural Engine, XNNPACK
   * true when compiled (it is a CPU library).
   */
  hasAccelerator: boolean;
  /** See the type. */
  canInit: boolean;
  /** Why `canInit` is false. */
  reason?: AccelerationProbeReason;
  /** One line of detail for `reason`, at most 400 characters. */
  message?: string;
};

/**
 * Probe `provider` through the shared native probe. `modelBase64` is the model whose session
 * is probed (a base64 ONNX file); without it the built-in tiny model is used. `provider` is
 * `'<name>'` or `'<name>:<config file>'`, an entry an engine's `provider` option takes (so a
 * probe can test `'coreml:<file with ModelFormat=MLProgram>'`); it must name the probed
 * provider.
 */
function runProbe(
  name: string,
  modelBase64: string | undefined,
  provider: string | undefined,
  call: (
    model: string | undefined,
    entry: string | undefined
  ) => Promise<AccelerationSupport>
): Promise<AccelerationSupport> {
  try {
    const [model, entry] = probeArguments(name, modelBase64, provider);
    return call(model, entry);
  } catch (e) {
    return Promise.reject(e);
  }
}

function probeArguments(
  name: string,
  modelBase64: string | undefined,
  provider: string | undefined
): [string | undefined, string | undefined] {
  let entry: string | undefined;
  if (provider !== undefined) {
    const text = typeof provider === 'string' ? provider.trim() : '';
    if (text.length === 0 || /[\r\n]/.test(text)) {
      throw sdkError(
        PROVIDER_INVALID_REQUEST,
        'provider must be a non-empty single-line string.'
      );
    }
    if (text.split(':')[0]!.trim().toLowerCase() !== name) {
      throw sdkError(
        PROVIDER_INVALID_REQUEST,
        `The ${name} probe takes '${name}' or '${name}:<file>', not '${text}'.`
      );
    }
    entry = normalizeProviderEntry(text);
  }
  return [modelBase64, entry];
}

/**
 * Probe QNN (Qualcomm HTP) support on this device. QNN is Android only (iOS answers
 * `reason: 'platform'`). Without `modelBase64` the probe session is the QNN test model.
 *
 * @param modelBase64 - Model whose session is probed (base64 ONNX file).
 * @param provider - `'qnn'` or `'qnn:<file>'`.
 * @throws {Error} `PROVIDER_INVALID_REQUEST` — `provider` names another provider.
 * @throws {Error} `PROVIDER_QNN_PROBE_FAILED` — native QNN probe failed.
 */
export function getQnnSupport(
  modelBase64?: string,
  provider?: string
): Promise<AccelerationSupport> {
  return runProbe('qnn', modelBase64, provider, (model, entry) =>
    SherpaOnnx.getQnnSupport(model, entry)
  );
}

/**
 * List the ONNX Runtime execution providers compiled into this binary, lower case, as the
 * `provider` option names them: `'cpu'` (always listed), `'xnnpack'`, `'nnapi'`, `'coreml'`,
 * `'qnn'`. The same names on Android and iOS. A provider this SDK has no entry for is listed by
 * its ONNX Runtime name without the `ExecutionProvider` suffix, lower case.
 *
 * @throws {Error} `PROVIDER_LIST_FAILED` — native provider list failed.
 */
export function getAvailableProviders(): Promise<string[]> {
  return SherpaOnnx.getAvailableProviders();
}

/**
 * Probe NNAPI support on this device. NNAPI is Android only (iOS answers `reason: 'platform'`);
 * below Android API 27 `canInit` is false with `reason: 'os_version'`. `hasAccelerator` is true
 * when the NNAPI device list has a GPU or accelerator (Android 10+).
 *
 * @param modelBase64 - Model whose session is probed (base64 ONNX file).
 * @param provider - `'nnapi'` or `'nnapi:<file>'` (`NNAPI_FLAG_*` keys).
 * @throws {Error} `PROVIDER_INVALID_REQUEST` — `provider` names another provider.
 * @throws {Error} `PROVIDER_NNAPI_PROBE_FAILED` — native NNAPI probe failed.
 */
export function getNnapiSupport(
  modelBase64?: string,
  provider?: string
): Promise<AccelerationSupport> {
  return runProbe('nnapi', modelBase64, provider, (model, entry) =>
    SherpaOnnx.getNnapiSupport(model, entry)
  );
}

/**
 * Probe XNNPACK support on this device. XNNPACK is available wherever the ONNX Runtime build
 * lists it (the shipped Android and iOS builds do); without it the answer is
 * `providerCompiled: false`, `reason: 'not_compiled'`. `hasAccelerator` is true when it is
 * compiled: XNNPACK is a CPU library.
 *
 * @param modelBase64 - Model whose session is probed (base64 ONNX file).
 * @param provider - `'xnnpack'` or `'xnnpack:<file>'`.
 * @throws {Error} `PROVIDER_INVALID_REQUEST` — `provider` names another provider.
 * @throws {Error} `PROVIDER_XNNPACK_PROBE_FAILED` — native XNNPACK probe failed.
 */
export function getXnnpackSupport(
  modelBase64?: string,
  provider?: string
): Promise<AccelerationSupport> {
  return runProbe('xnnpack', modelBase64, provider, (model, entry) =>
    SherpaOnnx.getXnnpackSupport(model, entry)
  );
}

/**
 * Probe Core ML support on this device. Core ML is Apple only (Android answers
 * `reason: 'platform'`).
 * - `providerCompiled`: ONNX Runtime lists the Core ML execution provider.
 * - `hasAccelerator`: the device has an Apple Neural Engine (false on the Simulator).
 * - `canInit`: a session with `provider` (plain `'coreml'`: ONNX Runtime's defaults) built,
 *   Core ML took at least one node, and its output equals cpu's. Pass
 *   `'coreml:<file>'` to probe options such as `ModelFormat=MLProgram`.
 *
 * @param modelBase64 - Model whose session is probed (base64 ONNX file).
 * @param provider - `'coreml'` or `'coreml:<file>'`.
 * @throws {Error} `PROVIDER_INVALID_REQUEST` — `provider` names another provider.
 * @throws {Error} `PROVIDER_COREML_PROBE_FAILED` — native Core ML probe failed.
 */
export function getCoreMlSupport(
  modelBase64?: string,
  provider?: string
): Promise<AccelerationSupport> {
  return runProbe('coreml', modelBase64, provider, (model, entry) =>
    SherpaOnnx.getCoreMlSupport(model, entry)
  );
}
export { ProviderErrorCode } from './errors/commonErrorCodes';
