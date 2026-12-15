import { sdkError } from '../sdkError';
import { isAbortError } from '../pipeline/operationProgress';
import {
  createDownloadAbortError,
  DownloadTaskErrorCode,
} from './sources/errors';
import { exists, mkdir, readFile, stat } from '@dr.pogodin/react-native-fs';
import SherpaOnnx from '../NativeSherpaOnnx';
import { probeArchiveIntegrity } from '../extraction/archiveIntegrity';
import { makeModelOperationKey } from './activeModelOperations';
import { listDownloadedModels, getModelPath } from './localModels';
import {
  DownloadError,
  DOWNLOAD_ERROR_CODES,
  assertSupportedLayout,
} from './sources';
import {
  getArchivePath,
  getExtractionStatePath,
  getModelDir,
  getModelSourceDir,
  getReadyMarkerPath,
  listSourceStorageNames,
  rebaseStoredModelPath,
} from './paths';
import { ensureQnnStorage } from './qnnStorage';
import { resolveSourceIdForCategory } from './sourceResolution';
import { runPostDownloadProcessing } from './postDownloadProcessing';
import { getArchiveBytes } from './modelBytes';
import { getModelById } from './registry';
import {
  type DownloadResult,
  type ExtractOptions,
  type ExtractionState,
  type ModelCategory,
  PauseError,
} from './types';
import { removeModelTempDirs, resolveActualModelDir } from './validation';
import { removeFileTree } from './removeFileTree';

const EXTRACTION_STATE_PREFIX = '.extraction-state-';
const EXTRACTION_STATE_SUFFIX = '.json';

type ActiveExtractionOperation = {
  operationId: string;
  pauseRequested: boolean;
};

const activeExtractionOperations = new Map<string, ActiveExtractionOperation>();
const pendingExplicitPauseRequests = new Set<string>();

function makeExtractionOperationId(
  category: ModelCategory,
  id: string,
  sourceId: string
): string {
  return `extract:${makeModelOperationKey(category, id, sourceId)}`;
}

function resolveSourceId(source?: string | 'default'): string {
  if (!source || source === 'default') {
    return 'default';
  }

  return source;
}

export function consumePausedExtractionRequest(
  category: ModelCategory,
  id: string,
  source = 'default'
): boolean {
  const sourceId = resolveSourceIdForCategory(category, source);
  const key = makeModelOperationKey(category, id, sourceId);
  const hasRequest = pendingExplicitPauseRequests.has(key);
  if (hasRequest) {
    pendingExplicitPauseRequests.delete(key);
  }
  return hasRequest;
}

function createAbortError(): Error {
  return createDownloadAbortError('Extraction aborted');
}

async function cleanupCancelledExtraction(
  category: ModelCategory,
  id: string,
  sourceId: string
): Promise<void> {
  const statePath = getExtractionStatePath(category, id, sourceId);
  const modelDir = getModelDir(category, id, sourceId);

  try {
    await removeFileTree(statePath);
  } catch {
    // ignore
  }

  try {
    await removeFileTree(modelDir);
  } catch {
    // ignore
  }
}

async function runExtraction(
  category: ModelCategory,
  id: string,
  opts?: ExtractOptions,
  resumeState?: ExtractionState
): Promise<DownloadResult> {
  await ensureQnnStorage(category);
  const requestedSourceId = resolveSourceId(opts?.source);
  const sourceId = resolveSourceId(
    resumeState?.model.sourceId ?? requestedSourceId
  );

  const model = await getModelById(category, id, {
    source: sourceId,
  });
  if (!model) {
    throw sdkError(
      DownloadTaskErrorCode.INVALID_ARGUMENT,
      `Unknown model id: ${id}`
    );
  }

  if (model.layout.kind !== 'archive') {
    throw new DownloadError(
      DOWNLOAD_ERROR_CODES.INVALID_LAYOUT,
      `Model ${id} is not archive-layout; extraction is only for archive models.`
    );
  }

  assertSupportedLayout(model.layout);

  const downloadPath =
    resumeState?.archivePath ??
    getArchivePath(category, id, model.layout, model.assets, sourceId);
  const modelDir = resumeState?.modelDir ?? getModelDir(category, id, sourceId);
  const statePath = getExtractionStatePath(category, id, sourceId);

  if (!(await exists(downloadPath))) {
    throw sdkError(
      DownloadTaskErrorCode.FILES_MISSING,
      `Archive not found at ${downloadPath}. Download the model first or ensure the archive is present.`
    );
  }

  const archiveStat = await stat(downloadPath);
  const archiveBytes = getArchiveBytes(model);
  if (archiveBytes > 0 && archiveStat.size < archiveBytes) {
    throw new DownloadError(
      DOWNLOAD_ERROR_CODES.INTEGRITY_TRUNCATED,
      `Archive is truncated (${archiveStat.size}/${archiveBytes} bytes). Re-download or replace the file.`
    );
  }

  // Structural probe (bz2/zst/gz/xz) before extract when path is a known archive.
  const lowerPath = downloadPath.toLowerCase();
  if (
    opts?.enableIntegrityProbe !== false &&
    (lowerPath.endsWith('.tar.bz2') ||
      lowerPath.endsWith('.tar.zst') ||
      lowerPath.endsWith('.tar.gz') ||
      lowerPath.endsWith('.tar.xz'))
  ) {
    await probeArchiveIntegrity(downloadPath, {
      expectedBytes: archiveBytes > 0 ? archiveBytes : undefined,
    });
  }

  await mkdir(getModelSourceDir(category, id, sourceId));

  const key = makeModelOperationKey(category, id, sourceId);
  pendingExplicitPauseRequests.delete(key);
  const activeOperation: ActiveExtractionOperation = {
    operationId: makeExtractionOperationId(category, id, sourceId),
    pauseRequested: false,
  };
  activeExtractionOperations.set(key, activeOperation);

  const extractionSkipEntries =
    typeof resumeState?.lastEntryIndex === 'number'
      ? resumeState.lastEntryIndex + 1
      : 0;

  try {
    return await runPostDownloadProcessing({
      category,
      id,
      model,
      downloadPath,
      modelDir,
      isArchive: true,
      statePath,
      signal: opts?.signal,
      verifyChecksum: opts?.verifyChecksum,
      onChecksumMismatch: opts?.onChecksumMismatch,
      deleteArchiveAfterExtract: opts?.deleteArchiveAfterExtract,
      onProgress: opts?.onProgress,
      showExtractionNotifications: opts?.showExtractionNotifications,
      enableIntegrityProbe: opts?.enableIntegrityProbe,
      getDownloadedList: () =>
        listDownloadedModels(category, { source: sourceId }),
      extractionOperationId: activeOperation.operationId,
      extractionSkipEntries,
    });
  } catch (error) {
    if (activeOperation.pauseRequested) {
      consumePausedExtractionRequest(category, id, sourceId);
      throw new PauseError(category, id, 'Extraction paused');
    }

    if (isAbortError(error) || opts?.signal?.aborted) {
      await cleanupCancelledExtraction(category, id, sourceId);
      throw createAbortError();
    }

    throw error;
  } finally {
    activeExtractionOperations.delete(key);
  }
}

/**
 * Start extraction for a model. Archive must already exist.
 *
 * @throws {DownloadError} `DOWNLOAD_EXTRACT_UNSUPPORTED_FORMAT` — archive format is not supported.
 * @throws {DownloadError} `DOWNLOAD_INVALID_LAYOUT` — model is not archive-layout, or archive layout is invalid.
 * @throws {DownloadError} `DOWNLOAD_INTEGRITY_CHECKSUM_MISMATCH` — extracted bytes did not match the expected checksum.
 * @throws {PauseError} — extraction was paused.
 */
export async function extractModel(
  category: ModelCategory,
  id: string,
  opts?: ExtractOptions
): Promise<DownloadResult> {
  return runExtraction(category, id, opts);
}

export async function pauseExtraction(
  category: ModelCategory,
  id: string,
  source = 'default'
): Promise<void> {
  const sourceId = resolveSourceIdForCategory(category, source);
  const key = makeModelOperationKey(category, id, sourceId);
  pendingExplicitPauseRequests.add(key);

  const operation = activeExtractionOperations.get(key);
  const operationId =
    operation?.operationId ?? makeExtractionOperationId(category, id, sourceId);

  if (operation) {
    operation.pauseRequested = true;
  }

  try {
    await SherpaOnnx.cancelExtraction(operationId);
  } catch {
    // ignore pause races
  }
}

/**
 * Returns models with incomplete extractions in the given category.
 */
export async function getIncompleteExtractions(
  category: ModelCategory,
  options?: { source?: string | 'default' }
): Promise<ExtractionState[]> {
  await ensureQnnStorage(category);
  const sourceId = resolveSourceIdForCategory(category, options?.source);

  let names: string[];
  try {
    names = await listSourceStorageNames(category, sourceId);
  } catch {
    return [];
  }

  const results: ExtractionState[] = [];

  for (const name of names) {
    if (
      !name.startsWith(EXTRACTION_STATE_PREFIX) ||
      !name.endsWith(EXTRACTION_STATE_SUFFIX)
    ) {
      continue;
    }

    const modelId = name.slice(
      EXTRACTION_STATE_PREFIX.length,
      name.length - EXTRACTION_STATE_SUFFIX.length
    );
    const statePath = getExtractionStatePath(category, modelId, sourceId);

    let state: ExtractionState;
    try {
      const raw = await readFile(statePath, 'utf8');
      state = rebaseExtractionState(
        category,
        modelId,
        sourceId,
        JSON.parse(raw) as ExtractionState
      );
    } catch {
      continue;
    }

    const readyPath = getReadyMarkerPath(category, modelId, sourceId);
    if (await exists(readyPath)) {
      continue;
    }

    try {
      if (!(await exists(state.archivePath))) {
        continue;
      }

      const sourceStat = await stat(state.archivePath);
      const archiveBytes = getArchiveBytes(state.model);
      if (archiveBytes > 0 && sourceStat.size < archiveBytes) {
        continue;
      }
    } catch {
      continue;
    }

    results.push(state);
  }

  return results;
}

function rebaseExtractionState(
  category: ModelCategory,
  id: string,
  sourceId: string,
  state: ExtractionState
): ExtractionState {
  return {
    ...state,
    archivePath: rebaseStoredModelPath(
      category,
      id,
      sourceId,
      state.archivePath
    ),
    modelDir: rebaseStoredModelPath(category, id, sourceId, state.modelDir),
  };
}

/**
 * Resume an incomplete extraction.
 */
export async function resumeExtraction(
  category: ModelCategory,
  id: string,
  opts?: ExtractOptions
): Promise<DownloadResult> {
  await ensureQnnStorage(category);
  const sourceId = resolveSourceIdForCategory(category, opts?.source);
  const statePath = getExtractionStatePath(category, id, sourceId);
  if (!(await exists(statePath))) {
    return extractModel(category, id, opts);
  }

  let state: ExtractionState;
  try {
    const raw = await readFile(statePath, 'utf8');
    state = rebaseExtractionState(
      category,
      id,
      sourceId,
      JSON.parse(raw) as ExtractionState
    );
  } catch {
    return extractModel(category, id, opts);
  }

  if (state.modelId !== id || state.category !== category) {
    return extractModel(category, id, opts);
  }

  const readyPath = getReadyMarkerPath(category, id, sourceId);
  if (await exists(readyPath)) {
    try {
      await removeFileTree(statePath);
    } catch {
      // non-fatal
    }

    const localPath =
      (await getModelPath(category, id, { source: sourceId })) ??
      (await resolveActualModelDir(state.modelDir));

    return {
      modelId: id,
      localPath,
    };
  }

  return runExtraction(category, id, opts, state);
}

/**
 * Remove extraction state and partial extraction output.
 */
export async function deleteIncompleteExtraction(
  category: ModelCategory,
  id: string,
  source = 'default'
): Promise<void> {
  await ensureQnnStorage(category);
  const sourceId = resolveSourceIdForCategory(category, source);
  const statePath = getExtractionStatePath(category, id, sourceId);
  if (await exists(statePath)) {
    try {
      await removeFileTree(statePath);
    } catch {
      // ignore – may already be removed by a concurrent cleanup
    }
  }

  const modelDir = getModelDir(category, id, sourceId);
  if (await exists(modelDir)) {
    try {
      await removeFileTree(modelDir);
    } catch {
      // ignore – may already be removed by a concurrent cleanup
    }
  }

  await removeModelTempDirs(category, id, sourceId);
}
