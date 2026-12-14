/** HTP (Hexagon Tensor Processor) generation of a Snapdragon SoC. */
export type QnnHtpArch = 'V68' | 'V69' | 'V73' | 'V75' | 'V79' | 'V81';

const QNN_HTP_ARCHS: readonly string[] = [
  'V68',
  'V69',
  'V73',
  'V75',
  'V79',
  'V81',
];

/** True for an HTP generation the type names (the native table's values). @internal */
export function isQnnHtpArch(value: unknown): value is QnnHtpArch {
  return typeof value === 'string' && QNN_HTP_ARCHS.includes(value);
}

export type QnnDeviceReason =
  /** A Qualcomm SoC the SDK knows: QNN can be tried here. */
  | 'ok'
  /** iOS: QNN is Android only. */
  | 'platform'
  /** The SoC model cannot be read (below Android 12, or the field is empty). */
  | 'soc_unknown'
  /** The SoC is not made by Qualcomm. */
  | 'not_qualcomm'
  /** A Qualcomm SoC outside the table (no known HTP, or no QNN model packs). */
  | 'unsupported_soc';

const QNN_DEVICE_REASONS: readonly string[] = [
  'ok',
  'platform',
  'soc_unknown',
  'not_qualcomm',
  'unsupported_soc',
];

/** True for a reason the type names (the native judgement's values). @internal */
export function isQnnDeviceReason(value: unknown): value is QnnDeviceReason {
  return typeof value === 'string' && QNN_DEVICE_REASONS.includes(value);
}

/**
 * What the device reports, before any judgement (native, read once: the same facts the provider
 * pre-check reads). `soc` and `htpArch` come from the SDK's one native SoC table.
 */
export type QnnDeviceFacts = {
  platform: 'android' | 'ios';
  /** Android API level; 0 on iOS. */
  androidApi: number;
  /** `ro.soc.manufacturer` (`Build.SOC_MANUFACTURER`, API 31+), trimmed; `null` when unavailable. */
  socManufacturer: string | null;
  /** `ro.soc.model` (`Build.SOC_MODEL`, API 31+), trimmed; `null` when unavailable. */
  socModel: string | null;
  /** The Qualcomm SoC of the SDK's table the two values name (`'SM8650'`); `null` otherwise. */
  soc: string | null;
  /** HTP generation of `soc`; `null` when `soc` is. */
  htpArch: QnnHtpArch | null;
  /** The manufacturer is Qualcomm (`QTI`/`Qualcomm`). */
  isQualcomm: boolean;
  /** The native judgement of the facts (`QnnDeviceReason`): the one place that decides it. */
  reason: QnnDeviceReason;
  /** True when a test-only simulation (`setDebugQnnSimulation`) replaced the real values. */
  simulated: boolean;
};

export type QnnDeviceInfo = {
  platform: 'android' | 'ios';
  /** Android API level; `null` on iOS. */
  androidApi: number | null;
  /** The raw `ro.soc.manufacturer` (`Build.SOC_MANUFACTURER`). */
  socManufacturer: string | null;
  /** The raw `ro.soc.model` (`Build.SOC_MODEL`). */
  socModel: string | null;
  /** Normalized SoC name (`'SM8650'`), when the model is a Qualcomm one the SDK knows. */
  soc: string | null;
  /** The manufacturer is Qualcomm (`QTI`/`Qualcomm`). `false` when unknown. */
  isQualcomm: boolean;
  /** HTP generation of `soc`; `null` when unknown. */
  htpArch: QnnHtpArch | null;
  /** QNN can be tried on this device (`reason === 'ok'`). Says nothing about the runtime libraries. */
  eligible: boolean;
  reason: QnnDeviceReason;
  /** True when the facts are simulated (test-only). */
  simulated: boolean;
};

/** The device info of a device's native facts. Pure: the judgement (`facts.reason`) and the SoC table are native. */
export function evaluateQnnDevice(facts: QnnDeviceFacts): QnnDeviceInfo {
  const base = {
    platform: facts.platform,
    androidApi: facts.platform === 'android' ? facts.androidApi : null,
    socManufacturer: facts.socManufacturer,
    socModel: facts.socModel,
    simulated: facts.simulated,
  };
  const fail = (reason: QnnDeviceReason) => ({
    ...base,
    soc: null,
    isQualcomm: facts.isQualcomm,
    htpArch: null,
    eligible: false,
    reason,
  });
  if (facts.reason !== 'ok') return fail(facts.reason);
  // Native said ok: the SoC and its HTP generation are the native table's, taken as they are.
  return {
    ...base,
    soc: facts.soc,
    isQualcomm: true,
    htpArch: facts.htpArch,
    eligible: true,
    reason: 'ok',
  };
}
