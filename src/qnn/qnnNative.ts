import SherpaOnnx from '../NativeSherpaOnnx';
import { sdkError } from '../sdkError';
import {
  evaluateQnnDevice,
  isQnnHtpArch,
  isQnnDeviceReason,
  type QnnDeviceInfo,
  type QnnDeviceReason,
} from './qnnDevice';

/**
 * What this device is for QNN: the SoC it reports, whether it is a Qualcomm Snapdragon the SDK
 * knows, its HTP generation, and why QNN can or cannot be tried. It reads the device only (the
 * `ro.soc.manufacturer` and `ro.soc.model` properties of Android 12+, read natively once: the same
 * facts the provider pre-check compares a QNN pack with), never a file name. It
 * does not say that the QNN runtime libraries are present: see `probeQnnRuntime`.
 *
 * @throws {Error} `PROVIDER_QNN_DEVICE_INFO_FAILED` - the native read failed or answered a reason
 * this SDK does not know.
 */
export async function getQnnDeviceInfo(): Promise<QnnDeviceInfo> {
  const facts = await SherpaOnnx.getQnnDeviceFacts();
  if (!isQnnDeviceReason(facts.reason)) {
    throw sdkError(
      'PROVIDER_QNN_DEVICE_INFO_FAILED',
      `The native device check answered an unknown reason (${String(
        facts.reason
      )}).`
    );
  }
  return evaluateQnnDevice({
    platform: facts.platform === 'android' ? 'android' : 'ios',
    androidApi: typeof facts.androidApi === 'number' ? facts.androidApi : 0,
    socManufacturer: facts.socManufacturer ?? null,
    socModel: facts.socModel ?? null,
    soc: facts.soc ?? null,
    htpArch: isQnnHtpArch(facts.htpArch) ? facts.htpArch : null,
    isQualcomm: facts.isQualcomm === true,
    reason: facts.reason,
    simulated: facts.simulated === true,
  });
}

/** Why the QNN runtime probe fails: the device reasons, then what the runtime itself says. */
export type QnnProbeReason =
  | QnnDeviceReason
  /** `libQnnHtp.so` cannot be loaded: the app does not ship the Qualcomm libraries (or not this ABI). */
  | 'library_missing'
  /** The library loads but does not export `QnnInterface_getProviders`. */
  | 'symbol_missing'
  /** The library offers no usable QNN interface (an old or unknown runtime). */
  | 'no_provider'
  /** The HTP backend cannot be created. */
  | 'backend_create_failed'
  /** The HTP device cannot be created: usually the DSP library `libQnnHtpV<nn>Skel.so` is not found (`prepareQnnRuntime`, `skelDir`). */
  | 'device_create_failed';

/** Why preparing the process fails: the probe's library and device reasons, and two of its own. */
export type QnnRuntimeReason =
  | QnnDeviceReason
  | 'library_missing'
  /** `libQnnSystem.so` cannot be loaded (`libQnnHtp.so` is). */
  | 'system_library_missing'
  /** `ADSP_LIBRARY_PATH` could not be set. */
  | 'adsp_path_failed';

export type QnnRuntimeStatus = {
  /** A Hexagon HTP backend and device can be created. */
  ok: boolean;
  reason: QnnProbeReason;
  /** One line of detail. */
  message?: string;
  /** QNN build id of the loaded runtime (when ok). */
  buildId?: string;
  /** True when a test simulation answered (`setDebugQnnSimulation`). */
  simulated: boolean;
};

export type QnnPrepareStatus = {
  /** The process is prepared: `ADSP_LIBRARY_PATH` is set and both libraries are loaded. */
  ok: boolean;
  reason: QnnRuntimeReason;
  message?: string;
  simulated: boolean;
  /** `ADSP_LIBRARY_PATH` as it is now; `null` when nothing was set. */
  adspLibraryPath: string | null;
  /** `libQnnHtp.so` is loaded (and stays loaded for the process). */
  backendLoaded: boolean;
  /** `libQnnSystem.so` is loaded. */
  systemLoaded: boolean;
};

export type QnnPrepareOptions = {
  /**
   * Absolute directory with the DSP libraries (`libQnnHtpV<nn>Skel.so`) your app extracted or
   * ships. Added in front of `ADSP_LIBRARY_PATH`. Without it only the app's native library
   * directory and the system entries are searched.
   */
  skelDir?: string;
};

function notEligible(info: QnnDeviceInfo): QnnRuntimeStatus {
  return {
    ok: false,
    reason: info.reason as QnnProbeReason,
    message: `QNN is not available on this device (${info.reason})`,
    simulated: info.simulated,
  };
}

/**
 * Asks the QNN runtime whether a Hexagon HTP backend and device can be created. Checked in
 * order: the device (`getQnnDeviceInfo`; a phone without a Qualcomm SoC answers its reason and
 * nothing is loaded), the library `libQnnHtp.so` your app ships, its interface, the backend, the
 * device (this needs the DSP library: call `prepareQnnRuntime` first). The call frees what it
 * creates and the library stays loaded. It never ends the process: every failure is a `reason`.
 *
 * @throws {Error} `PROVIDER_QNN_DEVICE_INFO_FAILED` - the device check failed or the native side
 * answered a device reason this SDK does not know (see `getQnnDeviceInfo`).
 * @throws {Error} `PROVIDER_QNN_RUNTIME_FAILED` - the native call failed.
 */
export async function probeQnnRuntime(): Promise<QnnRuntimeStatus> {
  const info = await getQnnDeviceInfo();
  if (!info.eligible) return notEligible(info);
  const r = await SherpaOnnx.probeQnnRuntime();
  return {
    ok: r.ok === true,
    reason: r.reason as QnnProbeReason,
    ...(r.message ? { message: r.message } : {}),
    ...(r.buildId ? { buildId: r.buildId } : {}),
    simulated: r.simulated === true || info.simulated,
  };
}

/**
 * Prepares the process for the QNN runtime, once: sets `ADSP_LIBRARY_PATH` (your `skelDir`, the
 * app's native library directory, then the system entries; a path already in it is not added
 * again) and loads `libQnnHtp.so` and `libQnnSystem.so`, which then stay loaded. Call it before
 * `probeQnnRuntime` or any QNN engine. On a device that is not an eligible Qualcomm phone it does
 * nothing and answers the device reason. A missing library is `ok: false`,
 * `reason: 'library_missing'`, not an error.
 *
 * @throws {Error} `PROVIDER_INVALID_REQUEST` - `skelDir` is not an absolute path without `;` or a line break.
 * @throws {Error} `PROVIDER_QNN_DEVICE_INFO_FAILED` - the device check failed or the native side
 * answered a device reason this SDK does not know (see `getQnnDeviceInfo`).
 * @throws {Error} `PROVIDER_QNN_RUNTIME_FAILED` - the native call failed.
 */
export async function prepareQnnRuntime(
  options?: QnnPrepareOptions
): Promise<QnnPrepareStatus> {
  const skelDir = options?.skelDir;
  if (skelDir !== undefined) {
    if (
      typeof skelDir !== 'string' ||
      !skelDir.trim().startsWith('/') ||
      /[;\r\n]/.test(skelDir)
    ) {
      throw sdkError(
        'PROVIDER_INVALID_REQUEST',
        "skelDir must be an absolute path without ';' or a line break."
      );
    }
  }
  const info = await getQnnDeviceInfo();
  if (!info.eligible) {
    return {
      ok: false,
      reason: info.reason,
      message: `QNN is not available on this device (${info.reason})`,
      simulated: info.simulated,
      adspLibraryPath: null,
      backendLoaded: false,
      systemLoaded: false,
    };
  }
  const r = await SherpaOnnx.prepareQnnRuntime(skelDir?.trim() ?? null);
  return {
    ok: r.ok === true,
    reason: r.reason as QnnRuntimeReason,
    ...(r.message ? { message: r.message } : {}),
    simulated: r.simulated === true || info.simulated,
    adspLibraryPath: r.adspLibraryPath ?? null,
    backendLoaded: r.backendLoaded === true,
    systemLoaded: r.systemLoaded === true,
  };
}
