/** Whether a licence permits commercial use (when its obligations are met). */
export type CommercialUse = 'yes' | 'no' | 'unknown';

/** Duties that come with using a model under its licence. */
export type LicenseObligation =
  | 'attribution'
  | 'license_notice'
  | 'share_alike'
  | 'copyleft'
  | 'use_restrictions';

export const LICENSE_OBLIGATIONS: readonly LicenseObligation[] = [
  'attribution',
  'license_notice',
  'share_alike',
  'copyleft',
  'use_restrictions',
];

export interface LicenseTerms {
  commercial_use: CommercialUse;
  obligations: LicenseObligation[];
}

const A: LicenseObligation = 'attribution';
const N: LicenseObligation = 'license_notice';
const SA: LicenseObligation = 'share_alike';
const CL: LicenseObligation = 'copyleft';
const UR: LicenseObligation = 'use_restrictions';

const yes = (...obligations: LicenseObligation[]): LicenseTerms => ({
  commercial_use: 'yes',
  obligations,
});
const no: LicenseTerms = { commercial_use: 'no', obligations: [] };
const unknown: LicenseTerms = { commercial_use: 'unknown', obligations: [] };

/**
 * `license_type` (lower case) to terms.
 *
 * - `attribution`: credit the creator.
 * - `license_notice`: ship the licence text / copyright notice.
 * - `share_alike`: derivatives must use the same licence.
 * - `copyleft`: strong copyleft (GPL family); not usable in closed products.
 * - `use_restrictions`: behavioural / field-of-use limits in the licence.
 */
export const LICENSE_TERMS: Readonly<Record<string, LicenseTerms>> = {
  // Permissive
  'apache-2.0': yes(N),
  'mit': yes(N),
  'bsd-2-clause': yes(N),
  'bsd-3-clause': yes(N),
  'isc': yes(N),
  'zlib': yes(N),
  'unlicense': yes(),
  'public-domain': yes(),
  'cc0': yes(),
  'cc0-1.0': yes(),
  // Creative Commons attribution
  'cc-by': yes(A),
  'cc-by-3.0': yes(A),
  'cc-by-4.0': yes(A),
  // Creative Commons share-alike
  'cc-by-sa': yes(A, SA),
  'cc-by-sa-3.0-es': yes(A, SA),
  'cc-by-sa-4.0': yes(A, SA),
  // Copyleft
  'gpl': yes(N, CL),
  'gpl-2.0': yes(N, CL),
  'gpl-3.0': yes(N, CL),
  'agpl-3.0': yes(N, CL),
  'mpl-2.0': yes(N, CL),
  'lgpl': yes(N, CL),
  'lgpl-2.1': yes(N, CL),
  'lgpl-3.0': yes(N, CL),
  // Model licences
  'nvidia-open-model-license': yes(A, N, UR),
  'openmdw-1.1': yes(N),
  'openrail-m': yes(N, UR),
  // FunASR Model Open Source License 1.1: use, copy, modify and share; keep the
  // source, author and model names; a conduct clause can end the licence.
  'funasr-model-license-1.1': yes(A, UR),
  // Not for commercial use
  'cc-by-nc': no,
  'cc-by-nc-4.0': no,
  'cc-by-nc-nd-4.0': no,
  'cc-by-nc-sa': no,
  'cc-by-nc-sa-4.0': no,
  'custom-non-commercial': no,
  'custom-research-only': no,
  'research-only': no,
  'ngc-terms-of-use': no,
  'no-license': no,
  'proprietary-restricted': no,
  // Not determined
  'exhausted': unknown,
  'unknown': unknown,
  'see url': unknown,
};

/** Terms for a `license_type`; unlisted types are `unknown`. */
export function getLicenseTerms(licenseType: string): LicenseTerms {
  const terms = LICENSE_TERMS[licenseType.trim().toLowerCase()] ?? unknown;
  return {
    commercial_use: terms.commercial_use,
    obligations: [...terms.obligations],
  };
}
