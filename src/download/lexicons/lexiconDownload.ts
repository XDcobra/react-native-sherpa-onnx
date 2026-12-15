import { reportProgress } from '../../pipeline/operationProgress';
import {
  exists,
  mkdir,
  moveFile,
  readDir,
  stat,
} from '@dr.pogodin/react-native-fs';
import {
  makeDownloadTaskId,
  resolveDownloadHeaders,
  trackAssetDownloadTask,
  verifyDownloadedAssetChecksum,
} from '../assetDownload';
import { createForegroundDownloadTask } from '../foregroundDownload';
import { getLexiconsDir } from '../paths';
import { DownloadError, DOWNLOAD_ERROR_CODES } from '../sources/errors';
import { ModelCategory, type Progress } from '../types';
import { checkDiskSpace } from '../validation';
import { findLexicon, resolveLexiconSourceId } from './lexiconCatalog';
import { parseLexiconFileName } from './lexiconRules';
import type {
  DownloadLexiconOptions,
  DownloadLexiconResult,
  DownloadedLexicon,
  LexiconCatalogOptions,
} from './types';
import { removeFileTree } from '../removeFileTree';

function lexiconPath(sourceId: string, fileName: string): string {
  return `${getLexiconsDir(sourceId)}/${fileName}`;
}

async function removeIfExists(path: string): Promise<void> {
  try {
    await removeFileTree(path);
  } catch {
    // ignore
  }
}

/**
 * Downloads one lexicon asset of the source catalog into the shared lexicon directory
 * (one copy for all models). The catalog is refreshed once when it lacks `fileName`.
 * The file is written to a `.part` path and moved into place only after the size check
 * and the checksum passed, so a lexicon in the directory is always complete. A lexicon
 * that is already there is kept unless `overwrite` is set. Which model needs the file,
 * and when it may be deleted again, is the caller's decision.
 *
 * @throws {DownloadError} `DOWNLOAD_LEXICON_NOT_FOUND` — the source publishes no such lexicon.
 * @throws {DownloadError} `DOWNLOAD_DISK_SPACE_INSUFFICIENT` — not enough free space.
 * @throws {DownloadError} `DOWNLOAD_INTEGRITY_CHECKSUM_MISMATCH` — bytes did not match the checksum.
 * @throws {DownloadError} `DOWNLOAD_NETWORK_FAILED` / `DOWNLOAD_HTTP_STATUS` / `DOWNLOAD_SOURCE_AUTH_FAILED` — catalog fetch failed.
 * @throws An `AbortError` when `signal` aborts.
 */
export async function downloadLexicon(
  fileName: string,
  options?: DownloadLexiconOptions
): Promise<DownloadLexiconResult> {
  const sourceId = resolveLexiconSourceId(options?.source);
  const notFound = () =>
    new DownloadError(
      DOWNLOAD_ERROR_CODES.LEXICON_NOT_FOUND,
      `Source ${sourceId} publishes no lexicon "${fileName}"`,
      { source: sourceId, modelId: fileName }
    );
  if (!parseLexiconFileName(fileName)) {
    throw notFound();
  }

  const lexicon = await findLexicon(fileName, {
    source: sourceId,
    signal: options?.signal,
  });
  if (!lexicon) {
    throw notFound();
  }

  const destination = lexiconPath(sourceId, fileName);
  if (!options?.overwrite && (await exists(destination))) {
    return { fileName, path: destination, downloaded: false };
  }

  const space = await checkDiskSpace(lexicon.bytes ?? 0);
  if (!space.success) {
    throw new DownloadError(
      DOWNLOAD_ERROR_CODES.DISK_SPACE_INSUFFICIENT,
      `Insufficient disk space for ${fileName}: ${space.message}`,
      { source: sourceId, modelId: fileName }
    );
  }

  await mkdir(getLexiconsDir(sourceId));
  const partPath = `${destination}.part`;
  await removeIfExists(partPath);

  const total = lexicon.bytes ?? 0;
  const report = (bytes: number, bytesTotal: number) => {
    const totalBytes = Math.max(total, bytesTotal, bytes);
    const progress: Progress = {
      bytesProcessed: bytes,
      totalBytes,
      percent: totalBytes > 0 ? (bytes / totalBytes) * 100 : 0,
      phase: 'downloading',
      assetIndex: 0,
      assetCount: 1,
    };
    reportProgress(options?.onProgress, progress);
  };

  try {
    const task = createForegroundDownloadTask({
      id: makeDownloadTaskId(
        ModelCategory.Tts,
        `lexicon:${fileName}`,
        sourceId
      ),
      url: lexicon.url,
      destination: partPath,
      headers: resolveDownloadHeaders(sourceId),
    });
    await trackAssetDownloadTask({
      category: ModelCategory.Tts,
      id: fileName,
      sourceId,
      task,
      signal: options?.signal,
      onProgress: report,
    });
    if (lexicon.bytes != null && lexicon.bytes > 0) {
      const written = (await stat(partPath)).size;
      if (written !== lexicon.bytes) {
        throw new DownloadError(
          DOWNLOAD_ERROR_CODES.INTEGRITY_TRUNCATED,
          `Downloaded ${written} of ${lexicon.bytes} bytes for ${fileName}`,
          { source: sourceId, modelId: fileName }
        );
      }
    }
    await verifyDownloadedAssetChecksum({
      category: ModelCategory.Tts,
      modelId: fileName,
      sourceId,
      relativePath: fileName,
      filePath: partPath,
      expectedSha256: lexicon.sha256,
      verifyChecksum: options?.verifyChecksum,
      onChecksumMismatch: options?.onChecksumMismatch,
    });
    await removeIfExists(destination);
    await moveFile(partPath, destination);
  } catch (error) {
    await removeIfExists(partPath);
    throw error;
  }

  report(total, total);
  return { fileName, path: destination, downloaded: true };
}

/** Lexicons in the shared directory of a source (no network). */
export async function listDownloadedLexicons(
  options?: LexiconCatalogOptions
): Promise<DownloadedLexicon[]> {
  const sourceId = resolveLexiconSourceId(options?.source);
  let entries;
  try {
    entries = await readDir(getLexiconsDir(sourceId));
  } catch {
    return [];
  }
  const out: DownloadedLexicon[] = [];
  for (const entry of entries) {
    const info = parseLexiconFileName(entry.name);
    if (!info || !entry.isFile()) continue;
    out.push({
      fileName: entry.name,
      sourceId,
      path: entry.path,
      sizeBytes: entry.size,
      languageId: info.languageId,
      ...(info.language ? { language: info.language } : {}),
      ...(info.region ? { region: info.region } : {}),
    });
  }
  return out.sort((a, b) => a.fileName.localeCompare(b.fileName));
}

/** Local path of a downloaded lexicon, or `null` when it is not downloaded. */
export async function getLexiconPath(
  fileName: string,
  options?: LexiconCatalogOptions
): Promise<string | null> {
  if (!parseLexiconFileName(fileName)) return null;
  const path = lexiconPath(resolveLexiconSourceId(options?.source), fileName);
  return (await exists(path)) ? path : null;
}

/**
 * Deletes a downloaded lexicon. The SDK does not know which model still needs it; check
 * that before calling.
 *
 * @returns Whether a file was removed.
 */
export async function deleteLexicon(
  fileName: string,
  options?: LexiconCatalogOptions
): Promise<boolean> {
  const path = await getLexiconPath(fileName, options);
  if (!path) return false;
  await removeFileTree(path);
  return true;
}
