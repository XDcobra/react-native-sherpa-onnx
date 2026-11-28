import SherpaOnnx from './NativeSherpaOnnx';
import { parseCsvRecords } from './licensing/csv';
import { deriveModelCredit } from './licensing/credits';
import {
  LICENSE_OBLIGATIONS,
  getLicenseTerms,
  type CommercialUse,
  type LicenseObligation,
} from './licensing/terms';

/** libyuv (BSD-3-Clause + PATENTS). Submodule third_party/libyuv; full text: THIRD_PARTY_LICENSES/libyuv.txt */
export const LIBYUV_LICENSE = {
  name: 'libyuv',
  license: 'BSD-3-Clause',
  url: 'https://chromium.googlesource.com/libyuv/libyuv',
} as const;

/** libvpx (BSD-3-Clause + WebM PATENTS). Submodule third_party/libvpx; full text: THIRD_PARTY_LICENSES/libvpx.txt */
export const LIBVPX_LICENSE = {
  name: 'libvpx',
  license: 'BSD-3-Clause',
  url: 'https://github.com/webmproject/libvpx',
} as const;

export type {
  CommercialUse,
  LicenseObligation,
  LicenseTerms,
} from './licensing/terms';
export type { ModelCredit } from './licensing/credits';

/**
 * Licence record of one prebuilt model asset.
 *
 * `commercialUse` says whether the licence permits commercial use when its
 * `obligations` are met. Values come from the bundled CSV; empty
 * `obligations`, `creator`, `sourceUrl` and `convertedBy` fields are derived
 * from `licenseType` and the asset name (see `src/licensing`), non-empty
 * cells override the derived value. The CSV cell `none` in `obligations`
 * means "no obligations".
 */
export interface ModelLicense {
  assetName: string;
  licenseType: string;
  commercialUse: CommercialUse;
  obligations: LicenseObligation[];
  creator: string | null;
  sourceUrl: string | null;
  licenseUrl: string | null;
  convertedBy: string | null;
  confidence: string;
  detectionSource: string;
}

const MODEL_LICENSE_FILES: readonly { path: string; label: string }[] = [
  { path: 'asr-models-license-status.csv', label: 'ASR' },
  { path: 'qnn-asr-models-license-status.csv', label: 'QNN' },
  { path: 'tts-models-license-status.csv', label: 'TTS' },
  { path: 'punctuation-models-license-status.csv', label: 'punctuation' },
  { path: 'alignment-models-license-status.csv', label: 'alignment' },
  {
    path: 'speech-enhancement-models-license-status.csv',
    label: 'speech enhancement',
  },
  {
    path: 'source-separation-models-license-status.csv',
    label: 'source separation',
  },
  {
    path: 'speaker-recongition-models-license-status.csv',
    label: 'speaker embedding',
  },
  {
    path: 'speaker-segmentation-models-license-status.csv',
    label: 'speaker segmentation',
  },
  { path: 'diarization-models-license-status.csv', label: 'diarization' },
  { path: 'kws-models-license-status.csv', label: 'KWS' },
  { path: 'audio-tagging-models-license-status.csv', label: 'audio tagging' },
  { path: 'ocr-models-license-status.csv', label: 'OCR' },
];

const COMMERCIAL_USE_VALUES: readonly string[] = ['yes', 'no', 'unknown'];

/** Read all bundled model licence files; a failing file is skipped with a warning. */
export async function getModelLicenses(): Promise<ModelLicense[]> {
  const results = await Promise.allSettled(
    MODEL_LICENSE_FILES.map((f) =>
      SherpaOnnx.readAssetFileAsUtf8(`model_licenses/${f.path}`)
    )
  );
  const licenses: ModelLicense[] = [];
  results.forEach((result, i) => {
    if (result.status === 'fulfilled') {
      licenses.push(...parseModelLicenseCsv(result.value));
    } else {
      console.warn(
        `[SherpaOnnx] Failed to load ${
          MODEL_LICENSE_FILES[i]!.label
        } model licenses: ${result.reason}`
      );
    }
  });
  return licenses;
}

/** Parse one model licence CSV and fill the derived fields. */
export function parseModelLicenseCsv(csv: string): ModelLicense[] {
  const licenses: ModelLicense[] = [];
  for (const row of parseCsvRecords(csv)) {
    if (row.asset_name) licenses.push(toModelLicense(row));
  }
  return licenses;
}

/** Single mapping point: snake_case CSV columns to the camelCase public object. */
function toModelLicense(row: Record<string, string>): ModelLicense {
  const licenseType = row.license_type ?? '';
  const terms = getLicenseTerms(licenseType);
  const licenseUrl = row.license_url || null;
  const credit = deriveModelCredit(row.asset_name!, licenseUrl ?? '');
  const commercialUse = (row.commercial_use ?? '').toLowerCase();
  return {
    assetName: row.asset_name!,
    licenseType,
    commercialUse: COMMERCIAL_USE_VALUES.includes(commercialUse)
      ? (commercialUse as CommercialUse)
      : terms.commercialUse,
    obligations: parseObligations(row.obligations) ?? terms.obligations,
    creator: row.creator || credit.creator,
    sourceUrl: row.source_url || credit.sourceUrl,
    licenseUrl,
    convertedBy: row.converted_by || credit.convertedBy,
    confidence: row.confidence ?? '',
    detectionSource: row.detection_source ?? '',
  };
}

/** `a|b` list, `none` for an empty list, `undefined` when the cell is empty. */
function parseObligations(
  cell: string | undefined
): LicenseObligation[] | undefined {
  const value = (cell ?? '').trim().toLowerCase();
  if (value === '') return undefined;
  if (value === 'none') return [];
  return value
    .split('|')
    .map((o) => o.trim())
    .filter((o): o is LicenseObligation =>
      (LICENSE_OBLIGATIONS as readonly string[]).includes(o)
    );
}
