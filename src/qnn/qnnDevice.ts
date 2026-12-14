/** HTP (Hexagon Tensor Processor) generation of a Snapdragon SoC. */
export type QnnHtpArch = 'V68' | 'V69' | 'V73' | 'V75' | 'V79' | 'V81';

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

/** What the device reports, before any judgement (native). */
export type QnnDeviceFacts = {
  platform: 'android' | 'ios';
  /** Android API level; 0 on iOS. */
  androidApi: number;
  /** `Build.SOC_MANUFACTURER` (API 31+), trimmed; `null` when unavailable. */
  socManufacturer: string | null;
  /** `Build.SOC_MODEL` (API 31+), trimmed; `null` when unavailable. */
  socModel: string | null;
  /** True when a test-only simulation (`setDebugQnnSimulation`) replaced the real values. */
  simulated: boolean;
};

export type QnnDeviceInfo = {
  platform: 'android' | 'ios';
  /** Android API level; `null` on iOS. */
  androidApi: number | null;
  /** The raw `Build.SOC_MANUFACTURER`. */
  socManufacturer: string | null;
  /** The raw `Build.SOC_MODEL`. */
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

/**
 * SoCs QNN model packs exist for, with their HTP generation (upstream sherpa-onnx
 * `scripts/qnn/device_info.py`; the SoC ids of the pack reader in
 * `sherpa-onnx-qnn-pack-info.cpp` are a subset of these names).
 */
export const QNN_SOCS: Readonly<Record<string, QnnHtpArch>> = {
  SM8350: 'V68',
  SM8450: 'V69',
  SM8475: 'V69',
  SM8550: 'V73',
  SM8650: 'V75',
  SM8750: 'V79',
  SM8850: 'V81',
  SA8295: 'V68',
  SA8255: 'V73',
  QCS9100: 'V73',
};

/**
 * Normalizes a `Build.SOC_MODEL`: trims, upper-cases and drops a trailing variant such as `-AB`
 * or `P` (`'sm8550-ab'` gives `'SM8550'`). Returns `null` for anything that is not a Qualcomm
 * part number (`SM`/`SA`/`QCS` plus digits).
 */
export function normalizeQnnSoc(raw: string | null | undefined): string | null {
  if (typeof raw !== 'string') return null;
  const m = /^(SM|SA|QCS)(\d{4})(?:[-_ ]?[A-Z0-9]{1,3})?$/.exec(
    raw.trim().toUpperCase()
  );
  return m ? `${m[1]}${m[2]}` : null;
}

function isQualcommManufacturer(raw: string | null): boolean {
  if (!raw) return false;
  const v = raw.trim().toLowerCase();
  return v === 'qti' || v.includes('qualcomm');
}

/** The judgement about a device from its facts. Pure; the SoC table is `QNN_SOCS`. */
export function evaluateQnnDevice(facts: QnnDeviceFacts): QnnDeviceInfo {
  const base = {
    platform: facts.platform,
    androidApi: facts.platform === 'android' ? facts.androidApi : null,
    socManufacturer: facts.socManufacturer,
    socModel: facts.socModel,
    simulated: facts.simulated,
  };
  const fail = (reason: QnnDeviceReason, extra?: Partial<QnnDeviceInfo>) => ({
    ...base,
    soc: null,
    isQualcomm: isQualcommManufacturer(facts.socManufacturer),
    htpArch: null,
    eligible: false,
    reason,
    ...extra,
  });
  if (facts.platform !== 'android') return fail('platform');
  if (!facts.socModel || !facts.socManufacturer) return fail('soc_unknown');
  if (!isQualcommManufacturer(facts.socManufacturer))
    return fail('not_qualcomm');
  const soc = normalizeQnnSoc(facts.socModel);
  if (soc == null || !(soc in QNN_SOCS)) {
    return fail('unsupported_soc', { isQualcomm: true });
  }
  return {
    ...base,
    soc,
    isQualcomm: true,
    htpArch: QNN_SOCS[soc] ?? null,
    eligible: true,
    reason: 'ok',
  };
}
