import {
  DocumentDirectoryPath,
  exists,
  readDir,
  readFile,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import { rederiveCatalogFields } from './catalogHints';
import { emitModelsListUpdated } from './downloadEvents';
import { clearFailedDownload } from './failedDownload';
import {
  assertSafeModelId,
  getCachePath,
  getCacheDir,
  getDownloadStatePath,
  getExtractionStatePath,
  getManifestPath,
  getModelDir,
  getModelSourceDir,
  getModelsBaseDir,
  getReadyMarkerPath,
  getSourceModelsBaseDir,
  getSourceStorageDirs,
  sanitizeSourceId,
} from './paths';
import {
  ensureQnnStorage,
  forgetLegacyQnnModel,
  getQnnSourcesRoots,
} from './qnnStorage';
import { clearMemoryCacheForCategory } from './registry';
import { resolveSourceIdForCategory } from './sourceResolution';
import {
  ModelCategory,
  type ModelManifest,
  type ModelMeta,
  type ModelWithMetadata,
  type SourceSelectorOptions,
} from './types';
import { removeModelTempDirs, resolveActualModelDir } from './validation';
import { removeFileTree } from './removeFileTree';

/**
 * Source that holds model `id`. An explicit source id is used as is. For an omitted
 * `source` or `'default'` it is where the model is installed: the category's default
 * source first, then any other source that has it ready (a catalog lookup falls back
 * to other sources, so `ensureModel` can install there). Nothing installed: the
 * category's default source.
 */
async function resolveInstalledSourceId(
  category: ModelCategory,
  id: string,
  source?: string | 'default'
): Promise<string> {
  await ensureQnnStorage(category);
  const defaultSourceId = resolveSourceIdForCategory(category, source);
  if (source && source !== 'default') {
    return defaultSourceId;
  }
  if (await exists(getReadyMarkerPath(category, id, defaultSourceId))) {
    return defaultSourceId;
  }
  for (const sourceDir of await listSourceDirs(category)) {
    const name = sourceDir.replace(/\/+$/, '').split('/').pop() ?? '';
    if (
      name &&
      name !== sanitizeSourceId(defaultSourceId) &&
      (await exists(getReadyMarkerPath(category, id, name)))
    ) {
      return name;
    }
  }
  return defaultSourceId;
}

async function listSourceDirs(category: ModelCategory): Promise<string[]> {
  const roots =
    category === ModelCategory.Qnn
      ? getQnnSourcesRoots()
      : [`${getModelsBaseDir(category)}/sources`];
  const dirs: string[] = [];
  for (const root of roots) {
    if (!(await exists(root))) continue;
    const entries = await readDir(root);
    dirs.push(
      ...entries
        .filter((entry) => entry.isDirectory())
        .map((entry) => entry.path)
    );
  }
  return dirs;
}

export async function listInstalledSourceIds(
  category: ModelCategory
): Promise<string[]> {
  return [
    ...new Set(
      (await listSourceDirs(category)).map(
        (dir) => dir.replace(/\/+$/, '').split('/').pop()!
      )
    ),
  ];
}

function isSelectedStorageDir(
  category: ModelCategory,
  baseDir: string,
  id: string
): boolean {
  if (category !== ModelCategory.Qnn) return true;
  return getModelSourceDir(category, id, baseDir.split('/').pop()!) === baseDir;
}

async function getListSourceDirs(
  category: ModelCategory,
  source?: string
): Promise<string[]> {
  await ensureQnnStorage(category);
  if (!source) return listSourceDirs(category);
  const sourceId = resolveSourceIdForCategory(category, source);
  return category === ModelCategory.Qnn
    ? getSourceStorageDirs(category, sourceId)
    : [getSourceModelsBaseDir(category, sourceId)];
}

/**
 * A model dir counts as downloaded only with both its manifest and the ready
 * marker: a download that starts again removes the marker but keeps the old
 * manifest until it finishes.
 */
async function isReadyModelDir(
  modelDir: string,
  manifestPath: string
): Promise<boolean> {
  return (await exists(manifestPath)) && (await exists(`${modelDir}/.ready`));
}

async function listDownloadedModelsAtBase(
  category: ModelCategory,
  baseDir: string
): Promise<ModelMeta[]> {
  if (!(await exists(baseDir))) {
    return [];
  }

  const entries = await readDir(baseDir);
  const models: ModelMeta[] = [];

  for (const entry of entries) {
    if (
      !entry.isDirectory() ||
      !isSelectedStorageDir(category, baseDir, entry.name)
    ) {
      continue;
    }

    const manifestPath = `${entry.path}/manifest.json`;
    if (!(await isReadyModelDir(entry.path, manifestPath))) {
      continue;
    }

    try {
      const raw = await readFile(manifestPath, 'utf8');
      const manifest = JSON.parse(raw) as ModelManifest;
      if (manifest.model) {
        const sourceId = manifest.model.sourceId || 'default';
        models.push({
          ...manifest.model,
          sourceId,
        });
      }
    } catch {
      // ignore invalid manifest
    }
  }

  // A manifest copies the detect fields of the catalog entry at install time; derive
  // them again so an install made with an older detect reads correctly.
  return rederiveCatalogFields(category, models);
}

export async function listDownloadedModels(
  category: ModelCategory,
  options?: SourceSelectorOptions
): Promise<ModelMeta[]> {
  const models: ModelMeta[] = [];
  const sourceDirs = await getListSourceDirs(category, options?.source);
  for (const sourceDir of sourceDirs) {
    const group = await listDownloadedModelsAtBase(category, sourceDir);
    models.push(...group);
  }

  return models;
}

export async function isModelDownloaded(
  category: ModelCategory,
  id: string,
  options?: SourceSelectorOptions
): Promise<boolean> {
  const sourceId = await resolveInstalledSourceId(
    category,
    id,
    options?.source
  );
  return exists(getReadyMarkerPath(category, id, sourceId));
}

export async function getModelPath(
  category: ModelCategory,
  id: string,
  options?: SourceSelectorOptions
): Promise<string | null> {
  const sourceId = await resolveInstalledSourceId(
    category,
    id,
    options?.source
  );
  const ready = await isModelDownloaded(category, id, { source: sourceId });
  if (!ready) {
    return null;
  }

  await updateModelLastUsed(category, id, { source: sourceId });
  return resolveActualModelDir(getModelDir(category, id, sourceId));
}

export async function updateModelLastUsed(
  category: ModelCategory,
  id: string,
  options?: SourceSelectorOptions
): Promise<void> {
  const sourceId = await resolveInstalledSourceId(
    category,
    id,
    options?.source
  );
  const manifestPath = getManifestPath(category, id, sourceId);
  if (!(await exists(manifestPath))) {
    return;
  }

  try {
    const raw = await readFile(manifestPath, 'utf8');
    const manifest = JSON.parse(raw) as ModelManifest;
    manifest.lastUsed = new Date().toISOString();
    await writeFile(manifestPath, JSON.stringify(manifest), 'utf8');
  } catch (error) {
    console.warn(`Failed to update lastUsed for ${category}:${id}:`, error);
  }
}

export async function listDownloadedModelsWithMetadata(
  category: ModelCategory,
  options?: SourceSelectorOptions
): Promise<ModelWithMetadata[]> {
  const models: ModelWithMetadata[] = [];
  for (const sourceDir of await getListSourceDirs(category, options?.source)) {
    models.push(...(await listWithMetadataAtBase(category, sourceDir)));
  }
  return models;
}

async function listWithMetadataAtBase(
  category: ModelCategory,
  baseDir: string
): Promise<ModelWithMetadata[]> {
  if (!(await exists(baseDir))) {
    return [];
  }

  const entries = await readDir(baseDir);
  const modelsWithMetadata: ModelWithMetadata[] = [];

  for (const entry of entries) {
    if (
      !entry.isDirectory() ||
      !isSelectedStorageDir(category, baseDir, entry.name)
    ) {
      continue;
    }

    const manifestPath = `${entry.path}/manifest.json`;
    if (!(await isReadyModelDir(entry.path, manifestPath))) {
      continue;
    }

    try {
      const raw = await readFile(manifestPath, 'utf8');
      const manifest = JSON.parse(raw) as ModelManifest;

      if (manifest.model) {
        modelsWithMetadata.push({
          model: {
            ...manifest.model,
            sourceId: manifest.model.sourceId || 'default',
          },
          downloadedAt: manifest.downloadedAt,
          lastUsed: manifest.lastUsed ?? null,
          sizeOnDisk: manifest.sizeOnDisk ?? entry.size,
          status: 'ready',
        });
      }
    } catch (error) {
      console.warn(
        `Failed to read manifest for ${category}:${entry.name}:`,
        error
      );
    }
  }

  const rederived = await rederiveCatalogFields(
    category,
    modelsWithMetadata.map((item) => item.model)
  );
  return modelsWithMetadata.map((item, i) => ({
    ...item,
    model: rederived[i] ?? item.model,
  }));
}

export async function cleanupLeastRecentlyUsed(
  category: ModelCategory,
  options?: {
    targetBytes?: number;
    maxModelsToDelete?: number;
    keepCount?: number;
    source?: string | 'default';
  }
): Promise<string[]> {
  const sourceId = resolveSourceIdForCategory(category, options?.source);
  const modelsWithMetadata = await listDownloadedModelsWithMetadata(category, {
    source: sourceId,
  });
  if (modelsWithMetadata.length === 0) {
    return [];
  }

  const keepCount = options?.keepCount ?? 1;
  if (modelsWithMetadata.length <= keepCount) {
    return [];
  }

  const sorted = modelsWithMetadata.sort((a, b) => {
    const aTime = a.lastUsed ?? a.downloadedAt;
    const bTime = b.lastUsed ?? b.downloadedAt;
    return new Date(aTime).getTime() - new Date(bTime).getTime();
  });

  const deletedIds: string[] = [];
  let bytesFreed = 0;
  const targetBytes = options?.targetBytes ?? 0;
  const maxToDelete = options?.maxModelsToDelete ?? sorted.length - keepCount;

  for (let i = 0; i < sorted.length - keepCount && i < maxToDelete; i += 1) {
    const item = sorted[i];
    if (!item) {
      continue;
    }

    try {
      await deleteModel(category, item.model.id, sourceId);
      deletedIds.push(item.model.id);
      bytesFreed += item.sizeOnDisk ?? 0;

      if (targetBytes > 0 && bytesFreed >= targetBytes) {
        break;
      }
    } catch (error) {
      console.warn(
        `[LRU Cleanup] Failed to delete ${category}:${item.model.id}:`,
        error
      );
    }
  }

  return deletedIds;
}

export async function deleteModel(
  category: ModelCategory,
  id: string,
  source = 'default'
): Promise<void> {
  assertSafeModelId(id); // before anything is resolved or deleted
  const sourceId = await resolveInstalledSourceId(category, id, source);
  const modelDir = getModelDir(category, id, sourceId);
  const sourceDir =
    category === ModelCategory.Qnn
      ? getModelSourceDir(category, id, sourceId)
      : getSourceModelsBaseDir(category, sourceId);
  const legacyArchivePath = `${sourceDir}/${id}.tar.bz2`;
  const legacyOnnxPath = `${modelDir}/${id}.onnx`;
  const downloadStatePath = getDownloadStatePath(category, id, sourceId);
  const extractionStatePath = getExtractionStatePath(category, id, sourceId);

  // legacyOnnxPath lies inside modelDir: removed with it.
  await removeFileTree(modelDir);
  await removeFileTree(legacyArchivePath);
  await removeFileTree(legacyOnnxPath);
  await removeFileTree(downloadStatePath);
  await removeFileTree(extractionStatePath);
  await clearFailedDownload(category, id, sourceId);
  await removeModelTempDirs(category, id, sourceId);

  if (category === ModelCategory.Qnn) {
    // A conflicting directory may exist in both roots after an upgrade or restore.
    for (const dir of getSourceStorageDirs(category, sourceId)) {
      if (dir === sourceDir) continue;
      for (const path of [
        modelDir,
        legacyArchivePath,
        downloadStatePath,
        extractionStatePath,
      ]) {
        await removeFileTree(dir + path.slice(sourceDir.length));
      }
      await removeFileTree(`${dir}/.download-failed-${id}.json`);
      await removeFileTree(`${dir}/.tmp-${id}-active`);
    }
    forgetLegacyQnnModel(sanitizeSourceId(sourceId), id);
  }

  const list = await listDownloadedModels(category, { source: sourceId });
  emitModelsListUpdated(category, list);
}

export async function clearModelsCache(
  category: ModelCategory,
  options?: SourceSelectorOptions
): Promise<void> {
  const sourceId = options?.source;

  if (sourceId) {
    const cachePath = getCachePath(
      category,
      resolveSourceIdForCategory(category, sourceId)
    );
    await removeFileTree(cachePath);
  } else {
    const cacheDir = getCacheDir();
    if (await exists(cacheDir)) {
      const entries = await readDir(cacheDir);
      const baseName = getCachePath(category).split('/').pop() ?? '';
      const prefix = baseName.replace(/\.json$/i, '');

      for (const entry of entries) {
        if (!entry.isFile()) {
          continue;
        }

        if (
          entry.name === `${prefix}.json` ||
          entry.name.startsWith(`${prefix}--`)
        ) {
          await removeFileTree(entry.path);
        }
      }
    }
  }

  clearMemoryCacheForCategory(category);
}

/** Documents directory. Use getModelsBaseDir for the QNN no-backup location. */
export async function getStorageBasePath(): Promise<string> {
  return DocumentDirectoryPath;
}
