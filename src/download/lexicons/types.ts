import type { Progress, DownloadOptions } from '../types';

/** One lexicon asset a source publishes (catalog entry). */
export type LexiconMeta = {
  /** File name, `lexicon-<id>.txt`; the key of every lexicon API. */
  fileName: string;
  sourceId: string;
  /** Raw id of the file name (`en-us`, `vi`, `zh-g2pw`). */
  languageId: string;
  /** Language subtag when the id parses as a language or language-region pair. */
  language?: string;
  /** Upper-case region subtag when the id parses as a language-region pair. */
  region?: string;
  url: string;
  bytes?: number;
  sha256?: string;
};

/** A lexicon file in the shared lexicon directory. */
export type DownloadedLexicon = {
  fileName: string;
  sourceId: string;
  /** Absolute path; pass it to the TTS init option `lexicon`. */
  path: string;
  sizeBytes: number;
  languageId: string;
  language?: string;
  region?: string;
};

export type LexiconCatalogOptions = {
  source?: string | 'default';
};

export type RefreshLexiconsOptions = LexiconCatalogOptions & {
  forceRefresh?: boolean;
  cacheTtlMinutes?: number;
  signal?: AbortSignal;
};

export type DownloadLexiconOptions = LexiconCatalogOptions & {
  onProgress?: (progress: Progress) => void;
  signal?: AbortSignal;
  /** Download again when the file is already there. */
  overwrite?: boolean;
  verifyChecksum?: boolean;
  onChecksumMismatch?: DownloadOptions['onChecksumMismatch'];
};

export type DownloadLexiconResult = {
  fileName: string;
  path: string;
  /** False when the file was already there and not downloaded again. */
  downloaded: boolean;
};
