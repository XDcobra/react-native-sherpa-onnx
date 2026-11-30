import {
  exists,
  mkdir,
  readFile,
  stat,
  unlink,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import { extractTarBz2 } from '../extraction/extractTarBz2';
import {
  registerActivePostProcess,
  setSupplementsFetching,
  unregisterActivePostProcess,
} from './activeModelOperations';
import { emitDownloadProgress, emitModelsListUpdated } from './downloadEvents';
import { pruneEspeakData } from './espeakData';
import {
  RETRY_FROM_BY_STEP,
  clearFailedDownload,
  writeFailedDownload,
} from './failedDownload';
import { refreshModels } from './registry';
import {
  getExtractionStatePath,
  getManifestPath,
  getReadyMarkerPath,
} from './paths';
import {
  downloadSupplements,
  getArchiveBytes,
  getSupplementBytes,
} from './supplementFiles';
import { DOWNLOAD_ERROR_CODES, DownloadError } from './sources/errors';
import type { DownloadErrorCode } from './sources/errors';
import {
  type ChecksumMismatchInfo,
  type DownloadFailedStep,
  type DownloadResult,
  type ExtractionState,
  type ModelCategory,
  type ModelMeta,
  type Progress,
  type ProgressPhase,
  isPauseError,
} from './types';
import {
  resolveActualModelDir,
  validateChecksum,
  validateExtractedFiles,
} from './validation';

/**
 * A source can replace a file under the same name (a new upload of a release asset).
 * A cached catalog then still holds the old digest. Reload the model's entry from its
 * source once, bypassing the cache, and return the new digest if it changed.
 */
async function replacedUpstreamSha256(
  category: ModelCategory,
  model: ModelMeta
): Promise<string | null> {
  try {
    const models = await refreshModels(category, {
      forceRefresh: true,
      ...(model.sourceId ? { source: model.sourceId } : {}),
    });
    const fresh = models.find((m) => m.id === model.id)?.sha256?.toLowerCase();
    return fresh && fresh !== model.sha256?.toLowerCase() ? fresh : null;
  } catch {
    return null;
  }
}

function extractionProgressPhase(
  skipEntriesTarget: number,
  entryIndex: number | undefined
): ProgressPhase {
  if (
    skipEntriesTarget > 0 &&
    typeof entryIndex === 'number' &&
    entryIndex < skipEntriesTarget
  ) {
    return 'extracting_resume_skipping';
  }
  return 'extracting';
}

async function persistPausedExtractionState(
  extractionStatePath: string,
  params: {
    category: ModelCategory;
    id: string;
    downloadPath: string;
    modelDir: string;
    model: ModelMeta;
    lastEntryIndex: number;
    lastEntryPath: string;
  }
): Promise<void> {
  const {
    category,
    id,
    downloadPath,
    modelDir,
    model,
    lastEntryIndex,
    lastEntryPath,
  } = params;

  let startedAt = new Date().toISOString();
  let effectiveLastEntryIndex = lastEntryIndex;
  let effectiveLastEntryPath = lastEntryPath;
  try {
    if (await exists(extractionStatePath)) {
      const raw = await readFile(extractionStatePath, 'utf8');
      const prev = JSON.parse(raw) as Partial<ExtractionState>;
      if (typeof prev.startedAt === 'string') {
        startedAt = prev.startedAt;
      }
      if (
        effectiveLastEntryIndex < 0 &&
        typeof prev.lastEntryIndex === 'number' &&
        prev.lastEntryIndex >= 0
      ) {
        effectiveLastEntryIndex = prev.lastEntryIndex;
        effectiveLastEntryPath =
          typeof prev.lastEntryPath === 'string' ? prev.lastEntryPath : '';
      }
    }
  } catch {
    // keep defaults
  }

  const doc: ExtractionState = {
    modelId: id,
    category,
    phase: 'extracting',
    startedAt,
    archivePath: downloadPath,
    modelDir,
    model,
    lastEntryIndex: effectiveLastEntryIndex,
    lastEntryPath: effectiveLastEntryPath,
  };

  try {
    await writeFile(extractionStatePath, JSON.stringify(doc), 'utf8');
  } catch {
    // non-fatal; resume may still work from partial native state only in edge cases
  }
}

async function discardResumeState(
  category: ModelCategory,
  id: string,
  sourceId: string | undefined,
  statePath: string
): Promise<void> {
  for (const path of [
    statePath,
    getExtractionStatePath(category, id, sourceId),
  ]) {
    try {
      if (await exists(path)) {
        await unlink(path);
      }
    } catch {
      // non-fatal
    }
  }
}

export type RunPostDownloadProcessingOptions = {
  category: ModelCategory;
  id: string;
  model: ModelMeta;
  downloadPath: string;
  modelDir: string;
  isArchive: boolean;
  statePath: string;
  signal?: AbortSignal;
  verifyChecksum?: boolean;
  /** Checksum check for supplement files; default `verifyChecksum`. */
  verifySupplementChecksum?: boolean;
  onChecksumMismatch?: (issue: ChecksumMismatchInfo) => Promise<boolean>;
  deleteArchiveAfterExtract?: boolean;
  onProgress?: (progress: Progress) => void;
  getDownloadedList: () => Promise<ModelMeta[]>;
  showExtractionNotifications?: boolean;
  extractionNotificationTitle?: string;
  extractionNotificationText?: string;
  extractionOperationId?: string;
  extractionSkipEntries?: number;
  enableIntegrityProbe?: boolean;
  /**
   * Retry of a failed download from `finish`: the model directory is already extracted
   * and validated, so only the supplements, the ready marker and the manifest remain.
   * `sizeOnDisk` is the extracted size recorded at the failure.
   */
  finishOnly?: { sizeOnDisk?: number };
};

type StepContext = {
  step: DownloadFailedStep;
  /** Extracted size of an archive, for the manifest. */
  extractedBytes: number;
  /** The ready marker and manifest are written; a later error is not an install failure. */
  installed: boolean;
};

const DEFAULT_ERROR_CODE: Record<DownloadFailedStep, DownloadErrorCode> = {
  extract: DOWNLOAD_ERROR_CODES.EXTRACT_FAILED,
  checksum: DOWNLOAD_ERROR_CODES.INTEGRITY_CHECKSUM_MISMATCH,
  validate: DOWNLOAD_ERROR_CODES.VALIDATION_FAILED,
  supplements: DOWNLOAD_ERROR_CODES.NETWORK_FAILED,
  finalize: DOWNLOAD_ERROR_CODES.FINALIZE_FAILED,
};

async function removePath(path: string): Promise<void> {
  try {
    if (await exists(path)) {
      await unlink(path);
    }
  } catch {
    // non-fatal
  }
}

/**
 * Keeps what the retry step needs (see `RETRY_FROM_BY_STEP`), removes the rest, and
 * writes the failure record the app lists after a restart.
 */
async function recordFailure(
  options: RunPostDownloadProcessingOptions,
  ctx: StepContext,
  error: unknown
): Promise<void> {
  const { category, id, model, downloadPath, modelDir, isArchive } = options;
  const sourceId = model.sourceId;
  const retryFrom = RETRY_FROM_BY_STEP[ctx.step];

  await discardResumeState(category, id, sourceId, options.statePath);

  if (retryFrom === 'download') {
    // The archive, or the downloaded files inside the model dir, are bad or incomplete.
    if (isArchive) {
      await removePath(downloadPath);
    }
    await removePath(modelDir);
  } else if (isArchive && options.deleteArchiveAfterExtract !== false) {
    await removePath(downloadPath);
  }

  try {
    await writeFailedDownload({
      modelId: id,
      sourceId,
      category,
      phase: 'failed',
      model,
      failedStep: ctx.step,
      errorCode:
        error instanceof DownloadError
          ? error.code
          : DEFAULT_ERROR_CODE[ctx.step],
      message: error instanceof Error ? error.message : String(error),
      retryFrom,
      failedAt: new Date().toISOString(),
      ...(retryFrom === 'finish' && ctx.extractedBytes > 0
        ? { sizeOnDisk: ctx.extractedBytes }
        : {}),
    });
  } catch {
    // The files are cleaned up; without the record the app only loses the listing.
  }
}

/**
 * A pause while the supplements are fetched: the model is extracted and validated, so
 * the archive is dropped and the entry stays listed as paused with `resumeFrom: 'finish'`
 * (see `InterruptedDownload`). The resume state is the download state file.
 */
async function keepPausedFinish(
  options: RunPostDownloadProcessingOptions,
  ctx: StepContext
): Promise<void> {
  const { category, id, model, downloadPath, isArchive, statePath } = options;
  const sourceId = model.sourceId;

  let startedAt = new Date().toISOString();
  try {
    const prev = JSON.parse(await readFile(statePath, 'utf8')) as {
      startedAt?: unknown;
    };
    if (typeof prev.startedAt === 'string') {
      startedAt = prev.startedAt;
    }
  } catch {
    // no earlier state; keep the default
  }

  await discardResumeState(category, id, sourceId, statePath);
  await clearFailedDownload(category, id, sourceId);
  if (isArchive && options.deleteArchiveAfterExtract !== false) {
    await removePath(downloadPath);
  }

  try {
    await writeFile(
      statePath,
      JSON.stringify({
        modelId: id,
        sourceId,
        category,
        phase: 'downloading',
        resumeFrom: 'finish',
        startedAt,
        downloadPath,
        layout: model.layout,
        model,
        totalBytes: model.bytes,
        ...(ctx.extractedBytes > 0 ? { sizeOnDisk: ctx.extractedBytes } : {}),
      }),
      'utf8'
    );
  } catch {
    // Without the state the entry is gone; the model dir is cleaned by the next download.
  }
}

export async function runPostDownloadProcessing(
  options: RunPostDownloadProcessingOptions
): Promise<DownloadResult> {
  const { category, id, model } = options;
  const sourceId = model.sourceId;

  registerActivePostProcess(category, id, sourceId);

  const ctx: StepContext = {
    step: options.finishOnly ? 'supplements' : 'extract',
    extractedBytes: options.finishOnly?.sizeOnDisk ?? 0,
    installed: false,
  };

  try {
    const result = await runPostDownloadProcessingBody(options, ctx);
    await clearFailedDownload(category, id, sourceId);
    return result;
  } catch (error) {
    // A pause or cancel keeps its resume state (an abort is how a paused extraction
    // leaves). A pause while the supplements are fetched keeps the extracted model and
    // resumes from `finish`. Any other error is a failure: drop the resume state, or the
    // entry is listed as an incomplete (paused) download after every app restart, and
    // leave a failure record that says where a retry continues.
    if (!(error instanceof Error && error.name === 'AbortError')) {
      if (isPauseError(error) && ctx.step === 'supplements' && !ctx.installed) {
        await keepPausedFinish(options, ctx);
      } else if (ctx.installed || isPauseError(error)) {
        await discardResumeState(category, id, sourceId, options.statePath);
      } else {
        await recordFailure(options, ctx, error);
      }
    }
    throw error;
  } finally {
    setSupplementsFetching(category, id, sourceId, false);
    unregisterActivePostProcess(category, id, sourceId);
  }
}

function createAbortError(): Error {
  const abortError = new Error('Operation aborted');
  abortError.name = 'AbortError';
  return abortError;
}

async function runPostDownloadProcessingBody(
  options: RunPostDownloadProcessingOptions,
  ctx: StepContext
): Promise<DownloadResult> {
  if (options.signal?.aborted) {
    throw createAbortError();
  }

  if (!options.finishOnly) {
    await extractAndVerify(options, ctx);
  }

  return finishInstall(options, ctx);
}

/** Truncation check, extraction, checksum and validation of the extracted files. */
async function extractAndVerify(
  options: RunPostDownloadProcessingOptions,
  ctx: StepContext
): Promise<void> {
  const {
    category,
    id,
    model,
    downloadPath,
    modelDir,
    isArchive,
    signal,
    verifyChecksum,
    onChecksumMismatch,
    onProgress,
    showExtractionNotifications,
    extractionNotificationTitle,
    extractionNotificationText,
    extractionOperationId,
    extractionSkipEntries,
    enableIntegrityProbe,
  } = options;

  const isAborted = (): boolean => Boolean(signal?.aborted);
  const sourceId = model.sourceId;

  let extractResult: {
    success: boolean;
    path?: string;
    sha256?: string;
  } | null = null;

  if (isArchive) {
    try {
      const archiveStat = await stat(downloadPath);
      const archiveBytes = getArchiveBytes(model);
      if (archiveBytes > 0 && archiveStat.size < archiveBytes) {
        throw new DownloadError(
          DOWNLOAD_ERROR_CODES.INTEGRITY_TRUNCATED,
          `Archive file is truncated (${archiveStat.size}/${archiveBytes} bytes). Please retry the download.`,
          { source: sourceId, category, modelId: id }
        );
      }
    } catch (error) {
      if (error instanceof DownloadError) {
        throw error;
      }
    }

    await mkdir(modelDir);

    const extractionStatePath = getExtractionStatePath(category, id, sourceId);
    const isResumeExtract =
      typeof extractionSkipEntries === 'number' && extractionSkipEntries > 0;

    if (!isResumeExtract) {
      try {
        await writeFile(
          extractionStatePath,
          JSON.stringify({
            modelId: id,
            category,
            phase: 'extracting',
            startedAt: new Date().toISOString(),
            archivePath: downloadPath,
            modelDir,
            model,
          }),
          'utf8'
        );
      } catch {
        // non-fatal; resume after crash may not be possible for this run
      }
    }

    const outcome = await extractTarBz2(
      downloadPath,
      modelDir,
      true,
      (event) => {
        if (isAborted()) {
          return;
        }

        if (event.totalBytes > 0) {
          ctx.extractedBytes = event.totalBytes;
        }

        const skipTarget = extractionSkipEntries ?? 0;
        const entryIdx = event.entryIndex;
        const progress: Progress = {
          bytesProcessed: event.bytes,
          totalBytes: event.totalBytes,
          percent: event.percent,
          phase: extractionProgressPhase(skipTarget, entryIdx),
          archiveEntryIndex:
            typeof entryIdx === 'number' ? entryIdx : undefined,
        };

        onProgress?.(progress);
        emitDownloadProgress(category, id, progress);
      },
      signal,
      {
        showNotificationsEnabled: showExtractionNotifications !== false,
        notificationTitle: extractionNotificationTitle,
        notificationText: extractionNotificationText,
      },
      {
        operationId: extractionOperationId,
        skipEntries: extractionSkipEntries,
        skipIntegrityProbe: enableIntegrityProbe === false,
      }
    );

    if (!outcome.success && outcome.paused) {
      await persistPausedExtractionState(extractionStatePath, {
        category,
        id,
        downloadPath,
        modelDir,
        model,
        lastEntryIndex: outcome.lastEntryIndex,
        lastEntryPath: outcome.lastEntryPath,
      });
      throw createAbortError();
    }

    extractResult = outcome;
  }

  ctx.step = 'checksum';
  const shouldVerifyChecksum = verifyChecksum !== false;
  if (shouldVerifyChecksum && model.sha256) {
    const expectedSha = model.sha256.toLowerCase();
    let issue: ChecksumMismatchInfo | null = null;

    if (isArchive) {
      const actualSha = extractResult?.sha256?.toLowerCase();

      if (!actualSha) {
        issue = {
          category,
          modelId: id,
          filePath: downloadPath,
          expected: model.sha256,
          reason: 'DOWNLOAD_CHECKSUM_FAILED',
        };
      } else if (actualSha !== expectedSha) {
        issue = {
          category,
          modelId: id,
          filePath: downloadPath,
          expected: expectedSha,
          actual: actualSha,
          reason: 'DOWNLOAD_CHECKSUM_MISMATCH',
        };
      }
    } else {
      const checksumResult = await validateChecksum(downloadPath, expectedSha);
      if (!checksumResult.success) {
        issue = {
          category,
          modelId: id,
          filePath: downloadPath,
          expected: expectedSha,
          reason:
            checksumResult.error === 'DOWNLOAD_CHECKSUM_MISMATCH'
              ? 'DOWNLOAD_CHECKSUM_MISMATCH'
              : 'DOWNLOAD_CHECKSUM_FAILED',
        };
      }
    }

    if (issue?.reason === 'DOWNLOAD_CHECKSUM_MISMATCH') {
      const fresh = await replacedUpstreamSha256(category, model);
      if (fresh != null) {
        const matchesFresh = isArchive
          ? extractResult?.sha256?.toLowerCase() === fresh
          : (await validateChecksum(downloadPath, fresh)).success;
        if (matchesFresh) issue = null;
      }
    }

    if (issue) {
      const keepFile = onChecksumMismatch
        ? await onChecksumMismatch(issue)
        : false;

      if (!keepFile) {
        throw new DownloadError(
          DOWNLOAD_ERROR_CODES.INTEGRITY_CHECKSUM_MISMATCH,
          'Checksum verification failed and file was rejected',
          { source: sourceId, category, modelId: id }
        );
      }
    }
  }

  if (isAborted()) {
    throw createAbortError();
  }

  ctx.step = 'validate';
  const filesValidation = await validateExtractedFiles(modelDir, category);
  if (!filesValidation.success) {
    throw new DownloadError(
      DOWNLOAD_ERROR_CODES.VALIDATION_FAILED,
      `Extracted files validation failed: ${
        filesValidation.message ?? 'unknown reason'
      }`,
      { source: sourceId, category, modelId: id }
    );
  }

  // The SDK does not read espeak-ng data (GPL, about 20 MB unpacked): drop it from packs built
  // for espeak-ng, keeping the empty directory as the marker the lexicon check reads.
  if (isArchive) {
    try {
      await pruneEspeakData(await resolveActualModelDir(modelDir));
    } catch {
      // Unused data; a failed cleanup must not fail the download.
    }
  }
}

/**
 * Supplements, ready marker, manifest and cleanup. A failure here keeps the extracted
 * model directory (`retryFrom: 'finish'`); abort surfaces as AbortError, which the
 * callers clean up like any other cancel.
 */
async function finishInstall(
  options: RunPostDownloadProcessingOptions,
  ctx: StepContext
): Promise<DownloadResult> {
  const {
    category,
    id,
    model,
    downloadPath,
    modelDir,
    isArchive,
    statePath,
    signal,
    verifyChecksum,
    verifySupplementChecksum,
    onChecksumMismatch,
    deleteArchiveAfterExtract,
    onProgress,
    getDownloadedList,
  } = options;

  const isAborted = (): boolean => Boolean(signal?.aborted);
  const sourceId = model.sourceId;
  const extractedTotalBytes = ctx.extractedBytes;

  // Files the pack does not ship (for example an English lexicon) go next to the model
  // files, before the ready marker.
  ctx.step = 'supplements';
  const supplementBytes = getSupplementBytes(model);
  if (model.supplements?.length) {
    // Stays set until post-processing has handled the outcome (see `rejectPause`).
    setSupplementsFetching(category, id, sourceId, true);
    await downloadSupplements({
      category,
      model,
      sourceId,
      targetDir: await resolveActualModelDir(modelDir),
      signal,
      verifyChecksum: verifySupplementChecksum ?? verifyChecksum,
      onChecksumMismatch,
      onProgress,
      precedingBytes: Math.max(0, model.bytes - supplementBytes),
      precedingAssetCount: model.assets.length,
    });
  }

  if (isAborted()) {
    throw createAbortError();
  }

  ctx.step = 'finalize';
  await writeFile(getReadyMarkerPath(category, id, sourceId), 'ready', 'utf8');

  const now = new Date().toISOString();
  let sizeOnDisk: number | undefined;

  if (isArchive && extractedTotalBytes > 0) {
    sizeOnDisk = extractedTotalBytes;
  } else if (!isArchive) {
    if (model.assets.length > 1) {
      sizeOnDisk = model.assets.reduce(
        (sum, asset) => sum + (asset.bytes ?? 0),
        0
      );
    } else {
      try {
        const sourceStat = await stat(downloadPath);
        sizeOnDisk = sourceStat.size;
      } catch {
        // ignore
      }
    }
  }
  if (sizeOnDisk != null) {
    sizeOnDisk += supplementBytes;
  }

  await writeFile(
    getManifestPath(category, id, sourceId),
    JSON.stringify({
      downloadedAt: now,
      lastUsed: now,
      model,
      sizeOnDisk,
    }),
    'utf8'
  );
  ctx.installed = true;

  try {
    if (await exists(statePath)) {
      await unlink(statePath);
    }
  } catch {
    // non-fatal
  }

  if (isArchive) {
    try {
      const extractionStatePath = getExtractionStatePath(
        category,
        id,
        sourceId
      );
      if (
        extractionStatePath !== statePath &&
        (await exists(extractionStatePath))
      ) {
        await unlink(extractionStatePath);
      }
    } catch {
      // non-fatal
    }
  }

  if (isArchive && deleteArchiveAfterExtract !== false) {
    try {
      if (await exists(downloadPath)) {
        await unlink(downloadPath);
      }
    } catch (error) {
      console.warn(
        `[Download] Failed to delete archive after extraction for ${category}:${id}:`,
        error instanceof Error ? error.message : String(error)
      );
    }
  }

  const list = await getDownloadedList();
  emitModelsListUpdated(category, list);

  const resolvedPath = await resolveActualModelDir(modelDir);
  return {
    modelId: id,
    localPath: resolvedPath,
  };
}
