import {
  DocumentDirectoryPath,
  exists,
  readDir,
} from '@dr.pogodin/react-native-fs';
import { ModelCategory } from './types';
import { sdkError } from '../sdkError';
import { DownloadTaskErrorCode } from './sources/errors';
import type { SourceAssetEntry, SourceAssetLayout } from './sources/types';
import {
  getLegacyQnnSourceDir,
  getQnnModelsBaseDir,
  usesLegacyQnnStorage,
} from './qnnStorage';

type CategoryConfig = {
  tag: string;
  /**
   * Further release tags of the same category. GitHub caps a release at 1000
   * assets, so upstream continues a long list in numbered tags.
   */
  extraTags?: readonly string[];
  cacheFile: string;
  baseDir: string;
};

export const DEFAULT_SOURCE_ID = 'default';

export const CATEGORY_CONFIG: Record<ModelCategory, CategoryConfig> = {
  [ModelCategory.Tts]: {
    tag: 'tts-models',
    cacheFile: 'tts-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/tts`,
  },
  [ModelCategory.Stt]: {
    tag: 'asr-models',
    cacheFile: 'asr-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/stt`,
  },
  [ModelCategory.Vad]: {
    tag: 'asr-models',
    cacheFile: 'vad-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/vad`,
  },
  [ModelCategory.Punctuation]: {
    tag: 'punctuation-models',
    cacheFile: 'punctuation-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/punctuation`,
  },
  [ModelCategory.Diarization]: {
    tag: 'speaker-segmentation-models',
    cacheFile: 'diarization-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/diarization`,
  },
  [ModelCategory.Enhancement]: {
    tag: 'speech-enhancement-models',
    cacheFile: 'enhancement-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/enhancement`,
  },
  [ModelCategory.Separation]: {
    tag: 'source-separation-models',
    cacheFile: 'separation-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/separation`,
  },
  [ModelCategory.SpeakerEmbedding]: {
    tag: 'speaker-recongition-models',
    cacheFile: 'speaker-embedding-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/speaker-embedding`,
  },
  [ModelCategory.Qnn]: {
    tag: 'asr-models-qnn-binary',
    extraTags: ['asr-models-qnn-binary-2', 'asr-models-qnn-binary-3'],
    cacheFile: 'qnn-models.json',
    get baseDir() {
      return getQnnModelsBaseDir();
    },
  },
  [ModelCategory.Alignment]: {
    tag: 'alignment-models',
    cacheFile: 'alignment-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/alignment`,
  },
  [ModelCategory.Ocr]: {
    tag: 'ocr-models',
    cacheFile: 'ocr-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/ocr`,
  },
  // LanguageId reuses STT Whisper packs (same asr-models tag + on-disk stt dir).
  // Catalog list/refresh aliases STT in registry.ts; do not use a separate install root.
  [ModelCategory.LanguageId]: {
    tag: 'asr-models',
    cacheFile: 'asr-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/stt`,
  },
  [ModelCategory.Kws]: {
    tag: 'kws-models',
    cacheFile: 'kws-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/kws`,
  },
  [ModelCategory.AudioTagging]: {
    tag: 'audio-tagging-models',
    cacheFile: 'audio-tagging-models.json',
    baseDir: `${DocumentDirectoryPath}/sherpa-onnx/models/audio-tagging`,
  },
};

export function getCategoryTag(category: ModelCategory): string {
  return CATEGORY_CONFIG[category].tag;
}

/** The primary tag followed by the continuation tags of a category. */
export function getCategoryTags(category: ModelCategory): string[] {
  const config = CATEGORY_CONFIG[category];
  return [config.tag, ...(config.extraTags ?? [])];
}

export function getCacheDir(): string {
  return `${DocumentDirectoryPath}/sherpa-onnx/cache`;
}

export function sanitizeSourceId(sourceId: string): string {
  return sourceId.replace(/[^a-zA-Z0-9_-]/g, '_');
}

export function getCachePath(
  category: ModelCategory,
  sourceId = DEFAULT_SOURCE_ID
): string {
  const cacheFile = CATEGORY_CONFIG[category].cacheFile;

  if (sourceId === DEFAULT_SOURCE_ID) {
    return `${getCacheDir()}/${cacheFile}`;
  }

  const baseName = cacheFile.replace(/\.json$/i, '');
  return `${getCacheDir()}/${baseName}--${sanitizeSourceId(sourceId)}.json`;
}

/** Directory of the downloaded lexicon files of one source, shared by all models. */
export function getLexiconsDir(sourceId: string): string {
  return `${DocumentDirectoryPath}/sherpa-onnx/lexicons/sources/${sanitizeSourceId(
    sourceId
  )}`;
}

/** Catalog cache file of the lexicons of one source. */
export function getLexiconCachePath(sourceId = DEFAULT_SOURCE_ID): string {
  if (sourceId === DEFAULT_SOURCE_ID) {
    return `${getCacheDir()}/lexicons.json`;
  }
  return `${getCacheDir()}/lexicons--${sanitizeSourceId(sourceId)}.json`;
}

/** Returns the configured root. QNN migration runs on the first async storage operation. */
export function getModelsBaseDir(category: ModelCategory): string {
  return CATEGORY_CONFIG[category].baseDir;
}

/**
 * Folder that holds the models of one source. `sourceId` is the concrete id of the
 * source the model was installed from (`ModelMeta.sourceId`); `'default'` is not
 * a folder, use {@link resolveSourceIdForCategory} to turn it into the category's
 * default source first. For QNN this is the configured no-backup destination.
 */
export function getSourceModelsBaseDir(
  category: ModelCategory,
  sourceId: string
): string {
  const sourceSegment = sanitizeSourceId(sourceId);
  return `${getModelsBaseDir(category)}/sources/${sourceSegment}`;
}

/** Directories to scan for existing artifacts, including legacy QNN entries. */
export function getSourceStorageDirs(
  category: ModelCategory,
  sourceId: string
): string[] {
  const primary = getSourceModelsBaseDir(category, sourceId);
  return category === ModelCategory.Qnn
    ? [primary, getLegacyQnnSourceDir(sanitizeSourceId(sourceId))]
    : [primary];
}

export async function readExistingDir(
  dir: string
): Promise<Awaited<ReturnType<typeof readDir>>> {
  return (await exists(dir)) ? readDir(dir) : [];
}

export async function listSourceStorageNames(
  category: ModelCategory,
  sourceId: string
): Promise<string[]> {
  const groups = await Promise.all(
    getSourceStorageDirs(category, sourceId).map(readExistingDir)
  );
  return [...new Set(groups.flat().map((entry) => entry.name))];
}

export function getModelSourceDir(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): string {
  if (category === ModelCategory.Qnn) {
    const segment = sanitizeSourceId(sourceId);
    if (usesLegacyQnnStorage(segment, modelId)) {
      return getLegacyQnnSourceDir(segment);
    }
  }
  return getSourceModelsBaseDir(category, sourceId);
}

/** Rebase absolute paths from state files moved with a legacy source directory. */
export function rebaseStoredModelPath(
  category: ModelCategory,
  modelId: string,
  sourceId: string,
  path: string
): string {
  if (category !== ModelCategory.Qnn) return path;
  const oldSource = getLegacyQnnSourceDir(sanitizeSourceId(sourceId));
  return path.startsWith(`${oldSource}/`)
    ? getModelSourceDir(category, modelId, sourceId) +
        path.slice(oldSource.length)
    : path;
}

/**
 * A model id is one folder name: it must not be empty, `.` or `..`, and must not contain a path
 * separator (`/`, `\`) or a NUL character, so no id can address anything but its own folder.
 *
 * @throws {Error} `DOWNLOAD_INVALID_ARGUMENT` — the id is not a single safe folder name.
 */
export function assertSafeModelId(modelId: string): void {
  if (
    typeof modelId !== 'string' ||
    modelId.length === 0 ||
    modelId === '.' ||
    modelId === '..' ||
    /[/\\\0]/.test(modelId)
  ) {
    throw sdkError(
      DownloadTaskErrorCode.INVALID_ARGUMENT,
      `Invalid model id: ${JSON.stringify(
        modelId
      )} (a model id is one folder name: not empty, not '.' or '..', no '/', '\\' or NUL)`
    );
  }
}

/**
 * Folder of one model. For an existing QNN install use `getModelPath` to wait
 * for migration and resolve the installed path before using its files.
 *
 * @throws {Error} `DOWNLOAD_INVALID_ARGUMENT` — `modelId` is not a single safe folder name.
 */
export function getModelDir(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): string {
  assertSafeModelId(modelId);
  return `${getModelSourceDir(category, modelId, sourceId)}/${modelId}`;
}

function normalizeRelativePath(relativePath: string): string {
  return relativePath.replace(/\\/g, '/').replace(/^\/+/, '');
}

export function assertSafeAssetRelativePath(relativePath: string): void {
  const unsafe =
    typeof relativePath !== 'string' ||
    relativePath.length === 0 ||
    relativePath.includes('\0') ||
    /^[/\\]/.test(relativePath) ||
    /^[A-Za-z]:/.test(relativePath) ||
    relativePath.split(/[/\\]/).includes('..');
  if (unsafe) {
    throw sdkError(
      DownloadTaskErrorCode.INVALID_ARGUMENT,
      `Invalid asset path: ${JSON.stringify(
        relativePath
      )} (it must stay inside the model folder: relative, no '..' segment, no NUL)`
    );
  }
}

export function getPrimaryAssetFilename(
  modelId: string,
  layout: SourceAssetLayout,
  assets: ReadonlyArray<SourceAssetEntry>
): string {
  const asset = assets[0];
  if (asset?.relativePath) {
    const normalized = normalizeRelativePath(asset.relativePath);
    const filename = normalized.split('/').pop();
    if (filename && filename.length > 0) {
      return filename;
    }
  }

  if (layout.kind === 'archive') {
    return `${modelId}.${layout.format}`;
  }

  return `${modelId}.onnx`;
}

/**
 * Destination of one asset inside its model folder.
 *
 * @throws {Error} `DOWNLOAD_INVALID_ARGUMENT` — `modelId` is not a safe folder name, or
 *   `relativePath` is absolute (leading `/` or `\`, or a drive letter), has a `..` segment or
 *   contains a NUL character: it could not stay inside the model folder.
 */
export function getAssetDestPath(
  category: ModelCategory,
  modelId: string,
  relativePath: string,
  sourceId: string
): string {
  assertSafeAssetRelativePath(relativePath);
  const normalized = normalizeRelativePath(relativePath);
  return `${getModelDir(category, modelId, sourceId)}/${normalized}`;
}

export function getArchivePath(
  category: ModelCategory,
  modelId: string,
  layout: SourceAssetLayout,
  assets: ReadonlyArray<SourceAssetEntry>,
  sourceId: string
): string {
  const primaryAssetFilename = getPrimaryAssetFilename(modelId, layout, assets);
  if (layout.kind === 'archive') {
    return `${getModelSourceDir(
      category,
      modelId,
      sourceId
    )}/${primaryAssetFilename}`;
  }

  return getAssetDestPath(category, modelId, primaryAssetFilename, sourceId);
}

export function getReadyMarkerPath(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): string {
  return `${getModelDir(category, modelId, sourceId)}/.ready`;
}

export function getManifestPath(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): string {
  return `${getModelDir(category, modelId, sourceId)}/manifest.json`;
}

export function getDownloadStatePath(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): string {
  return `${getModelSourceDir(
    category,
    modelId,
    sourceId
  )}/.download-state-${modelId}.json`;
}

/** Failure record of a download whose post-download processing failed. */
export function getDownloadFailedPath(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): string {
  return `${getModelSourceDir(
    category,
    modelId,
    sourceId
  )}/.download-failed-${modelId}.json`;
}

/** Token of the download manager's own temp dir `.tmp-{modelId}-{token}`. */
export const ACTIVE_TEMP_DIR_TOKEN = 'active';

export function getTempModelDir(
  category: ModelCategory,
  modelId: string,
  tempToken: string,
  sourceId: string
): string {
  return `${getModelSourceDir(
    category,
    modelId,
    sourceId
  )}/.tmp-${modelId}-${tempToken}`;
}

export function getExtractionStatePath(
  category: ModelCategory,
  modelId: string,
  sourceId: string
): string {
  return `${getModelSourceDir(
    category,
    modelId,
    sourceId
  )}/.extraction-state-${modelId}.json`;
}
