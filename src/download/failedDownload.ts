import {
  exists,
  readDir,
  readFile,
  unlink,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import { getDownloadFailedPath, getSourceModelsBaseDir } from './paths';
import {
  type DownloadFailedStep,
  type DownloadResumeFrom,
  type FailedDownload,
  type ModelCategory,
} from './types';

/**
 * What a failed post-download step leaves on disk, and where a retry continues.
 * The failure handler removes everything the `retryFrom` step does not need.
 *
 * | failedStep    | stays on disk                                   | retryFrom  |
 * | ------------- | ----------------------------------------------- | ---------- |
 * | `extract`     | nothing (archive and partial model dir removed) | `download` |
 * | `checksum`    | nothing                                         | `download` |
 * | `validate`    | nothing                                         | `download` |
 * | `supplements` | extracted model dir (archive removed)           | `finish`   |
 * | `finalize`    | extracted model dir (archive removed)           | `finish`   |
 *
 * A failed extraction is not told apart from a corrupt archive (the native error is
 * free text), so it is always retried from a fresh download. The archive is kept
 * after `supplements` / `finalize` only when `deleteArchiveAfterExtract` is `false`.
 */
export const RETRY_FROM_BY_STEP: Readonly<
  Record<DownloadFailedStep, DownloadResumeFrom>
> = {
  extract: 'download',
  checksum: 'download',
  validate: 'download',
  supplements: 'finish',
  finalize: 'finish',
};

/** Persisted failure record: the public entry plus what `finish` needs. */
export type FailedDownloadRecord = FailedDownload & {
  /** Extracted size before the supplements, for the manifest of a `finish` retry. */
  sizeOnDisk?: number;
};

const FAILED_PREFIX = '.download-failed-';
const FAILED_SUFFIX = '.json';

export async function writeFailedDownload(
  record: FailedDownloadRecord
): Promise<void> {
  await writeFile(
    getDownloadFailedPath(record.category, record.modelId, record.sourceId),
    JSON.stringify(record),
    'utf8'
  );
}

function isRecord(value: unknown): value is FailedDownloadRecord {
  const r = value as Partial<FailedDownloadRecord> | null;
  return (
    !!r &&
    r.phase === 'failed' &&
    typeof r.modelId === 'string' &&
    typeof r.failedStep === 'string' &&
    (r.retryFrom === 'download' || r.retryFrom === 'finish') &&
    !!r.model
  );
}

export async function readFailedDownload(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): Promise<FailedDownloadRecord | null> {
  const path = getDownloadFailedPath(category, modelId, sourceId);
  try {
    if (!(await exists(path))) {
      return null;
    }
    const parsed: unknown = JSON.parse(await readFile(path, 'utf8'));
    return isRecord(parsed) ? parsed : null;
  } catch {
    return null;
  }
}

export async function clearFailedDownload(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): Promise<void> {
  const path = getDownloadFailedPath(category, modelId, sourceId);
  try {
    if (await exists(path)) {
      await unlink(path);
    }
  } catch {
    // non-fatal
  }
}

export async function listFailedDownloads(
  category: ModelCategory,
  sourceId: string
): Promise<FailedDownloadRecord[]> {
  const baseDir = getSourceModelsBaseDir(category, sourceId);
  let names: string[];
  try {
    if (!(await exists(baseDir))) {
      return [];
    }
    names = (await readDir(baseDir)).map((entry) => entry.name);
  } catch {
    return [];
  }

  const records: FailedDownloadRecord[] = [];
  for (const name of names) {
    if (!name.startsWith(FAILED_PREFIX) || !name.endsWith(FAILED_SUFFIX)) {
      continue;
    }
    const modelId = name.slice(
      FAILED_PREFIX.length,
      name.length - FAILED_SUFFIX.length
    );
    const record = await readFailedDownload(category, modelId, sourceId);
    if (record) {
      records.push(record);
    }
  }
  return records;
}
