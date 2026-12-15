import { sdkError } from '../sdkError';
import {
  createDownloadAbortError,
  DOWNLOAD_ERROR_CODES,
} from '../download/sources/errors';
import { DeviceEventEmitter } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import {
  cancelNativeOperation,
  reportProgress,
} from '../pipeline/operationProgress';
import type { ExtractNotificationArgs, ExtractResult } from './types';

export type ExtractProgressEvent = {
  bytes: number;
  totalBytes: number;
  percent: number;
  entryIndex?: number;
  operationId?: string;
};

export type NativeExtractPathExtra = {
  skipEntries?: number;
  operationId?: string;
  /** When true, native Extract skips its integrity probe. */
  skipIntegrityProbe?: boolean;
};

/**
 * Path-based archive extraction (.tar.bz2 / .tar.zst / … — format auto-detected natively).
 *
 * On user pause (`pauseExtraction` / cancel), returns `{ success: false, paused: true, ... }`
 * with `lastEntryIndex` for resume. Other failures throw.
 */
export async function extractTarBz2(
  sourcePath: string,
  targetPath: string,
  force = true,
  onProgress?: (event: ExtractProgressEvent) => void,
  signal?: AbortSignal,
  notification?: ExtractNotificationArgs,
  extra?: NativeExtractPathExtra
): Promise<ExtractResult> {
  const skipEntries = extra?.skipEntries ?? 0;
  const operationId = extra?.operationId ?? sourcePath;

  let subscription: { remove: () => void } | null = null;
  let removeAbortListener: (() => void) | null = null;

  if (signal?.aborted) {
    throw createDownloadAbortError('Extraction aborted');
  }

  if (onProgress) {
    subscription = DeviceEventEmitter.addListener(
      'extractArchiveProgress',
      (event: ExtractProgressEvent & { sourcePath?: string }) => {
        if (event.sourcePath != null && event.sourcePath !== sourcePath) {
          return;
        }
        if (
          event.operationId != null &&
          event.operationId !== '' &&
          event.operationId !== operationId
        ) {
          return;
        }
        const safePercent = Math.max(0, Math.min(100, event.percent));
        reportProgress(onProgress, { ...event, percent: safePercent });
      }
    );
  }

  if (signal) {
    const onAbort = () =>
      cancelNativeOperation(() => SherpaOnnx.cancelExtraction(operationId));
    signal.addEventListener('abort', onAbort);
    removeAbortListener = () => signal.removeEventListener('abort', onAbort);
  }

  try {
    const result = await SherpaOnnx.extractArchive(
      sourcePath,
      targetPath,
      force,
      skipEntries,
      operationId,
      notification?.showNotificationsEnabled,
      notification?.notificationTitle,
      notification?.notificationText,
      extra?.skipIntegrityProbe === true
    );

    if (!result.success && result.paused) {
      if (signal?.aborted) {
        throw createDownloadAbortError(result.reason || 'Extraction aborted');
      }
      return {
        success: false,
        paused: true,
        lastEntryIndex: result.lastEntryIndex,
        lastEntryPath: result.lastEntryPath ?? '',
        bytesExtracted: result.bytesExtracted,
        reason: result.reason,
      };
    }

    if (!result.success) {
      const message = result.reason || 'Extraction failed';
      if (signal?.aborted || /cancel/i.test(message)) {
        throw createDownloadAbortError(message);
      }
      throw sdkError(DOWNLOAD_ERROR_CODES.EXTRACT_FAILED, message);
    }

    return {
      success: true,
      path: result.path,
      sha256: result.sha256,
    };
  } finally {
    subscription?.remove();
    removeAbortListener?.();
  }
}
