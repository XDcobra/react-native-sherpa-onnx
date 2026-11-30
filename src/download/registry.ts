import {
  exists,
  mkdir,
  readFile,
  writeFile,
} from '@dr.pogodin/react-native-fs';
import { rederiveCatalogFields } from './catalogHints';
import { CACHE_TTL_MINUTES } from './constants';
import { emitModelsListUpdated } from './downloadEvents';
import { filterLanguageIdWhisperModels } from './languageIdWhisper';
import { getCacheDir, getCachePath, getPrimaryAssetFilename } from './paths';
import {
  DownloadError,
  DOWNLOAD_ERROR_CODES,
  type RequestPolicy,
  type SourceModel,
} from './sources';
import {
  buildSourceFetchContext,
  ensureBuiltinSourcesRegistered,
  getDefaultSourceForCategory,
  getSource,
  listSources,
} from './sources/registry';
import {
  ModelCategory,
  type CachePayload,
  type CacheStatus,
  type ModelMeta,
} from './types';

/** LanguageId is a Whisper-filtered view over the STT (asr-models) catalog. */
function catalogCategoryFor(category: ModelCategory): ModelCategory {
  return category === ModelCategory.LanguageId ? ModelCategory.Stt : category;
}

function maybeFilterLanguageIdCatalog(
  category: ModelCategory,
  models: ModelMeta[]
): ModelMeta[] {
  if (category !== ModelCategory.LanguageId) {
    return models;
  }
  return filterLanguageIdWhisperModels(models).map((model) => ({
    ...model,
    category: ModelCategory.LanguageId,
  }));
}

type SourceSelector = {
  source?: string | 'default';
};

export type RefreshModelsOptions = {
  forceRefresh?: boolean;
  cacheTtlMinutes?: number;
  signal?: AbortSignal;
  requestPolicy?: RequestPolicy;
} & SourceSelector;

type CachePayloadWithSource = CachePayload & {
  sourceId?: string;
};

const memoryCacheBySourceCategory = new Map<string, CachePayload>();
const checksumCacheBySourceCategory = new Map<string, Map<string, string>>();

function cacheKey(category: ModelCategory, sourceId: string): string {
  return `${sourceId}:${category}`;
}

function resolveSourceId(
  category: ModelCategory,
  source?: string | 'default'
): string {
  ensureBuiltinSourcesRegistered();

  if (!source || source === 'default') {
    return getDefaultSourceForCategory(category);
  }

  return source;
}

function isCacheFresh(payload: CachePayload, ttlMinutes: number): boolean {
  const updated = new Date(payload.lastUpdated).getTime();
  if (!updated) {
    return false;
  }

  const ageMs = Date.now() - updated;
  // A timestamp in the future (clock moved back) must not keep the cache fresh forever.
  return ageMs >= 0 && ageMs < ttlMinutes * 60 * 1000;
}

function toModelMeta(
  sourceId: string,
  sourceModel: SourceModel
): ModelMeta | null {
  const primaryAsset = sourceModel.assets[0];
  if (!primaryAsset) {
    return null;
  }

  return {
    id: sourceModel.id,
    displayName: sourceModel.displayName,
    sourceId,
    layout: sourceModel.layout,
    assets: sourceModel.assets,
    ...(sourceModel.supplements?.length
      ? { supplements: sourceModel.supplements }
      : {}),
    bytes: sourceModel.bytes,
    sha256: primaryAsset.sha256,
    category: sourceModel.category,
    modelType: sourceModel.modelType,
    languages: sourceModel.languages,
    quantization: sourceModel.quantization,
    sizeTier: sourceModel.sizeTier,
    isStreaming: sourceModel.isStreaming,
    supportsQnn: sourceModel.supportsQnn,
    isHardwareSpecificUnsupported: sourceModel.isHardwareSpecificUnsupported,
  };
}

function toRequestPolicy(options?: RefreshModelsOptions): RequestPolicy {
  return options?.requestPolicy ?? { retries: 0 };
}

async function loadCacheFromDisk(
  category: ModelCategory,
  sourceId: string
): Promise<CachePayload | null> {
  const key = cacheKey(category, sourceId);
  const memoryCache = memoryCacheBySourceCategory.get(key);
  if (memoryCache) {
    return memoryCache;
  }

  const cachePath = getCachePath(category, sourceId);
  if (!(await exists(cachePath))) {
    return null;
  }

  const raw = await readFile(cachePath, 'utf8');
  const parsed = JSON.parse(raw) as CachePayloadWithSource;

  // The stored detect fields are a snapshot of the detect that wrote the file; derive
  // them again so a detect fix reaches an old cache without waiting for a refresh.
  const payload: CachePayload = {
    lastUpdated: parsed.lastUpdated,
    models: await rederiveCatalogFields(category, parsed.models ?? []),
  };

  memoryCacheBySourceCategory.set(key, payload);
  return payload;
}

async function saveCache(
  category: ModelCategory,
  sourceId: string,
  payload: CachePayload
): Promise<void> {
  await mkdir(getCacheDir());
  await writeFile(
    getCachePath(category, sourceId),
    JSON.stringify({
      ...payload,
      sourceId,
    }),
    'utf8'
  );

  memoryCacheBySourceCategory.set(cacheKey(category, sourceId), payload);
}

async function getChecksumsForSource(
  category: ModelCategory,
  sourceId: string,
  options?: RefreshModelsOptions
): Promise<Map<string, string>> {
  const key = cacheKey(category, sourceId);
  const cached = options?.forceRefresh
    ? undefined
    : checksumCacheBySourceCategory.get(key);
  if (cached) {
    return cached;
  }

  const provider = getSource(sourceId);
  if (!provider.getChecksums) {
    return new Map<string, string>();
  }

  try {
    const ctx = buildSourceFetchContext(sourceId, provider, {
      signal: options?.signal,
      requestPolicy: toRequestPolicy(options),
    });

    const checksums =
      (await provider.getChecksums?.(category, ctx)) ??
      new Map<string, string>();

    checksumCacheBySourceCategory.set(key, checksums);
    return checksums;
  } catch (error) {
    console.warn(
      `SherpaOnnxChecksum: Error fetching checksums for ${sourceId}:${category}:`,
      error
    );
    return new Map<string, string>();
  }
}

export async function listModels(
  category: ModelCategory,
  options?: SourceSelector
): Promise<ModelMeta[]> {
  ensureBuiltinSourcesRegistered();
  const storageCategory = catalogCategoryFor(category);
  const sourceId = resolveSourceId(storageCategory, options?.source);
  const cache = await loadCacheFromDisk(storageCategory, sourceId);
  return maybeFilterLanguageIdCatalog(category, cache?.models ?? []);
}

/**
 * Fetch and cache the model catalog for `category` from the selected source.
 * @throws {DownloadError} `DOWNLOAD_UNKNOWN_SOURCE` — `source` is not registered.
 * @throws {DownloadError} `DOWNLOAD_SOURCE_LIST_FAILED` — source does not support `category`.
 * @throws {DownloadError} `DOWNLOAD_NETWORK_FAILED` — catalog fetch failed before an HTTP status (no cache).
 * @throws {DownloadError} `DOWNLOAD_HTTP_STATUS` — catalog server returned a non-success status (no cache).
 * @throws {DownloadError} `DOWNLOAD_CANCELLED` — `signal` aborted (no cache).
 * @throws {DownloadError} `DOWNLOAD_SOURCE_AUTH_FAILED` — source rejected credentials (no cache).
 */
export async function refreshModels(
  category: ModelCategory,
  options?: RefreshModelsOptions
): Promise<ModelMeta[]> {
  ensureBuiltinSourcesRegistered();

  // LanguageId: refresh STT once, then return the Whisper multilingual slice.
  if (category === ModelCategory.LanguageId) {
    const sttModels = await refreshModels(ModelCategory.Stt, options);
    const filtered = maybeFilterLanguageIdCatalog(category, sttModels);
    emitModelsListUpdated(category, filtered);
    return filtered;
  }

  const sourceId = resolveSourceId(category, options?.source);
  const provider = getSource(sourceId);

  if (!provider.supportsCategory(category)) {
    throw new DownloadError(
      DOWNLOAD_ERROR_CODES.SOURCE_LIST_FAILED,
      `Source ${sourceId} does not support category ${category}`,
      {
        source: sourceId,
        category,
      }
    );
  }

  const ttl = options?.cacheTtlMinutes ?? CACHE_TTL_MINUTES;
  const cached = await loadCacheFromDisk(category, sourceId);

  if (!options?.forceRefresh && cached && isCacheFresh(cached, ttl)) {
    return cached.models;
  }

  try {
    const ctx = buildSourceFetchContext(sourceId, provider, {
      signal: options?.signal,
      requestPolicy: toRequestPolicy(options),
    });
    const sourceModels = await provider.listModels(category, ctx);

    const models = sourceModels
      .map((sourceModel) => toModelMeta(sourceId, sourceModel))
      .filter((model): model is ModelMeta => model != null)
      .filter((model) => model.isHardwareSpecificUnsupported !== true);

    const checksums = await getChecksumsForSource(category, sourceId, options);
    for (const model of models) {
      const archiveFilename = getPrimaryAssetFilename(
        model.id,
        model.layout,
        model.assets
      );
      // A digest the source itself reports for the asset (GitHub computes it from the
      // stored file, Hugging Face from the blob) is current by construction. A release
      // `checksum.txt` is maintained by a separate job and goes stale when an asset is
      // re-uploaded, so it only fills in assets that have no digest of their own.
      const checksum = checksums.get(archiveFilename);

      if (model.sha256) {
        model.sha256 = model.sha256.toLowerCase();
      } else if (checksum) {
        model.sha256 = checksum;
      }

      for (const supplement of model.supplements ?? []) {
        const supplementChecksum = checksums.get(supplement.relativePath);
        if (supplement.sha256) {
          supplement.sha256 = supplement.sha256.toLowerCase();
        } else if (supplementChecksum) {
          supplement.sha256 = supplementChecksum;
        }
      }
    }

    const payload: CachePayload = {
      lastUpdated: new Date().toISOString(),
      models,
    };

    await saveCache(category, sourceId, payload);
    emitModelsListUpdated(category, models);
    return models;
  } catch (error) {
    if (cached) {
      console.warn(
        `Failed to refresh models for ${sourceId}:${category}, using cached data:`,
        error
      );
      return cached.models;
    }

    throw error;
  }
}

export async function getModelsCacheStatus(
  category: ModelCategory,
  options?: SourceSelector
): Promise<CacheStatus> {
  const storageCategory = catalogCategoryFor(category);
  const sourceId = resolveSourceId(storageCategory, options?.source);
  const cached = await loadCacheFromDisk(storageCategory, sourceId);

  if (!cached) {
    return {
      lastUpdated: null,
      source: 'cache',
    };
  }

  return {
    lastUpdated: cached.lastUpdated,
    source: 'cache',
  };
}

export async function getModelById(
  category: ModelCategory,
  id: string,
  options?: SourceSelector
): Promise<ModelMeta | null> {
  const models = await listModels(category, options);
  const found = models.find((model) => model.id === id);
  if (found) {
    return found;
  }

  if (!options?.source || options.source === 'default') {
    ensureBuiltinSourcesRegistered();
    const defaultSourceId = getDefaultSourceForCategory(category);
    const providers = listSources();
    for (const provider of providers) {
      if (provider.id === defaultSourceId) {
        continue;
      }
      if (!provider.supportsCategory(category)) {
        continue;
      }

      const altModels = await listModels(category, { source: provider.id });
      const altFound = altModels.find((model) => model.id === id);
      if (altFound) {
        return altFound;
      }
    }
  }

  return null;
}

export function clearMemoryCacheForCategory(category: ModelCategory): void {
  for (const key of memoryCacheBySourceCategory.keys()) {
    if (key.endsWith(`:${category}`)) {
      memoryCacheBySourceCategory.delete(key);
    }
  }

  for (const key of checksumCacheBySourceCategory.keys()) {
    if (key.endsWith(`:${category}`)) {
      checksumCacheBySourceCategory.delete(key);
    }
  }
}
