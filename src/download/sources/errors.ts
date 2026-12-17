import { nativeErrorCode } from '../../nativeBridge/nativeErrors';
import { sdkError, type SdkError } from '../../sdkError';
import { sdkAbortError } from '../../pipeline/operationProgress';
import type { ModelCategory } from '../types';

export const DOWNLOAD_ERROR_CODES = {
  UNKNOWN_SOURCE: 'DOWNLOAD_UNKNOWN_SOURCE',
  SOURCE_LIST_FAILED: 'DOWNLOAD_SOURCE_LIST_FAILED',
  SOURCE_AUTH_FAILED: 'DOWNLOAD_SOURCE_AUTH_FAILED',
  NETWORK_FAILED: 'DOWNLOAD_NETWORK_FAILED',
  HTTP_STATUS: 'DOWNLOAD_HTTP_STATUS',
  INTEGRITY_CHECKSUM_MISMATCH: 'DOWNLOAD_INTEGRITY_CHECKSUM_MISMATCH',
  INTEGRITY_TRUNCATED: 'DOWNLOAD_INTEGRITY_TRUNCATED',
  EXTRACT_FAILED: 'DOWNLOAD_EXTRACT_FAILED',
  EXTRACT_UNSUPPORTED_FORMAT: 'DOWNLOAD_EXTRACT_UNSUPPORTED_FORMAT',
  VALIDATION_FAILED: 'DOWNLOAD_VALIDATION_FAILED',
  FINALIZE_FAILED: 'DOWNLOAD_FINALIZE_FAILED',
  LEXICON_NOT_FOUND: 'DOWNLOAD_LEXICON_NOT_FOUND',
  DISK_SPACE_INSUFFICIENT: 'DOWNLOAD_DISK_SPACE_INSUFFICIENT',
  CANCELLED: 'DOWNLOAD_CANCELLED',
  PAUSED: 'DOWNLOAD_PAUSED',
  INVALID_LAYOUT: 'DOWNLOAD_INVALID_LAYOUT',
} as const;

/**
 * Codes of the download task, the native downloader and the asset download that are not
 * part of the source contract. The public union covers both tables.
 */
export const DownloadTaskErrorCode = {
  /** Some files of the model failed to download: the retry downloads only those. */
  ASSETS_INCOMPLETE: 'DOWNLOAD_ASSETS_INCOMPLETE',
  CANCEL_FAILED: 'DOWNLOAD_CANCEL_FAILED',
  CHECKSUM_FAILED: 'DOWNLOAD_CHECKSUM_FAILED',
  CHECKSUM_MISMATCH: 'DOWNLOAD_CHECKSUM_MISMATCH',
  FILES_MISSING: 'DOWNLOAD_FILES_MISSING',
  INTERNAL_ERROR: 'DOWNLOAD_INTERNAL_ERROR',
  INVALID_ARGUMENT: 'DOWNLOAD_INVALID_ARGUMENT',
  INVALID_URL: 'DOWNLOAD_INVALID_URL',
  PAUSE_FAILED: 'DOWNLOAD_PAUSE_FAILED',
  QNN_STORAGE_RENAME_FAILED: 'DOWNLOAD_QNN_STORAGE_RENAME_FAILED',
  RESUME_FAILED: 'DOWNLOAD_RESUME_FAILED',
  START_FAILED: 'DOWNLOAD_START_FAILED',
} as const;

export type DownloadErrorCode =
  | (typeof DOWNLOAD_ERROR_CODES)[keyof typeof DOWNLOAD_ERROR_CODES]
  | (typeof DownloadTaskErrorCode)[keyof typeof DownloadTaskErrorCode];

export type DownloadErrorMetadata = {
  source?: string;
  category?: ModelCategory;
  status?: number;
  modelId?: string;
  cause?: unknown;
};

export class DownloadError extends Error {
  public readonly code: DownloadErrorCode;
  public readonly source?: string;
  public readonly category?: ModelCategory;
  public readonly status?: number;
  public readonly modelId?: string;
  override readonly cause?: unknown;

  constructor(
    code: DownloadErrorCode,
    message: string,
    metadata?: DownloadErrorMetadata
  ) {
    // `CODE: detail`, like every coded error (the prefix is not added twice).
    super(sdkError(code, message).message);
    this.name = 'DownloadError';
    this.code = code;
    this.source = metadata?.source;
    this.category = metadata?.category;
    this.status = metadata?.status;
    this.modelId = metadata?.modelId;
    this.cause = metadata?.cause;
  }
}

/**
 * @internal the error of a download, extraction or fetch stopped through its `signal`:
 * `name` is `'AbortError'`, `code` is `DOWNLOAD_CANCELLED`.
 */
export function createDownloadAbortError(message: string): SdkError {
  return sdkAbortError(DOWNLOAD_ERROR_CODES.CANCELLED, message);
}

/**
 * @internal the rejection of a failed native download: the native `errorCode` when it sent one,
 * else `DOWNLOAD_INTERNAL_ERROR`.
 */
export function nativeDownloadFailure(
  error: unknown,
  errorCode: unknown
): SdkError {
  // Both foreground downloaders report local out-of-space errors as -ENOSPC.
  if (errorCode === -28) {
    return sdkError(
      DOWNLOAD_ERROR_CODES.DISK_SPACE_INSUFFICIENT,
      typeof error === 'string' ? error : 'Insufficient disk space'
    );
  }
  const code =
    typeof errorCode === 'string' && errorCode.length > 0
      ? errorCode
      : DownloadTaskErrorCode.INTERNAL_ERROR;
  return sdkError(
    code,
    typeof error === 'string' ? error : String(errorCode ?? error)
  );
}

export function isDownloadError(error: unknown): error is DownloadError {
  return error instanceof DownloadError;
}

export function isDownloadErrorCode(value: string): value is DownloadErrorCode {
  return (
    Object.values<string>(DOWNLOAD_ERROR_CODES).includes(value) ||
    Object.values<string>(DownloadTaskErrorCode).includes(value)
  );
}

export function isPauseCompatibleError(error: unknown): boolean {
  if (!(error instanceof Error)) {
    return false;
  }

  if (error.name === 'PauseError') {
    return true;
  }

  return nativeErrorCode(error) === DOWNLOAD_ERROR_CODES.PAUSED;
}
