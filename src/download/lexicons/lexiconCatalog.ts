import { readTextFileOrNull, writeTextFile } from '../../fileio/textFile';
import { CACHE_TTL_MINUTES } from '../constants';
import { getLexiconCachePath } from '../paths';
import { DownloadError, DOWNLOAD_ERROR_CODES } from '../sources/errors';
import {
  buildSourceFetchContext,
  ensureBuiltinSourcesRegistered,
  getDefaultSourceForCategory,
  getSource,
} from '../sources/registry';
import { ModelCategory, type CacheStatus } from '../types';
import { parseLexiconFileName } from './lexiconRules';
import type {
  LexiconCatalogOptions,
  LexiconMeta,
  RefreshLexiconsOptions,
} from './types';

type LexiconCachePayload = {
  lastUpdated: string;
  sourceId: string;
  lexicons: LexiconMeta[];
};

const memoryCache = new Map<string, LexiconCachePayload>();

/** Concrete id of the source a lexicon call uses (`default` resolves to the TTS default). */
export function resolveLexiconSourceId(source?: string | 'default'): string {
  ensureBuiltinSourcesRegistered();
  if (!source || source === 'default') {
    return getDefaultSourceForCategory(ModelCategory.Tts);
  }
  return source;
}

function isFresh(payload: LexiconCachePayload, ttlMinutes: number): boolean {
  const updated = new Date(payload.lastUpdated).getTime();
  if (!updated) return false;
  const ageMs = Date.now() - updated;
  return ageMs >= 0 && ageMs < ttlMinutes * 60 * 1000;
}

async function loadCache(
  sourceId: string
): Promise<LexiconCachePayload | null> {
  const memory = memoryCache.get(sourceId);
  if (memory) return memory;
  const raw = await readTextFileOrNull(getLexiconCachePath(sourceId));
  if (raw === null) return null;
  const parsed = JSON.parse(raw) as Partial<LexiconCachePayload>;
  if (
    typeof parsed.lastUpdated !== 'string' ||
    !Array.isArray(parsed.lexicons)
  ) {
    return null;
  }
  const payload: LexiconCachePayload = {
    lastUpdated: parsed.lastUpdated,
    sourceId,
    lexicons: parsed.lexicons,
  };
  memoryCache.set(sourceId, payload);
  return payload;
}

/**
 * Cached lexicon catalog of a source (no network). Empty until
 * {@link refreshLexicons} ran once.
 */
export async function listLexicons(
  options?: LexiconCatalogOptions
): Promise<LexiconMeta[]> {
  const sourceId = resolveLexiconSourceId(options?.source);
  return (await loadCache(sourceId))?.lexicons ?? [];
}

/**
 * Fetches the lexicon assets a source publishes and caches them. Uses the cache while it
 * is younger than `cacheTtlMinutes` (default: the model catalog TTL) unless
 * `forceRefresh` is set. With a stale cache and a failing network the error is thrown.
 * @throws {DownloadError} `DOWNLOAD_UNKNOWN_SOURCE` — `source` is not registered.
 * @throws {DownloadError} `DOWNLOAD_SOURCE_LIST_FAILED` — the source publishes no lexicons.
 * @throws {DownloadError} `DOWNLOAD_NETWORK_FAILED` / `DOWNLOAD_HTTP_STATUS` / `DOWNLOAD_CANCELLED` / `DOWNLOAD_SOURCE_AUTH_FAILED` — as `refreshModels`.
 */
export async function refreshLexicons(
  options?: RefreshLexiconsOptions
): Promise<LexiconMeta[]> {
  const sourceId = resolveLexiconSourceId(options?.source);
  const provider = getSource(sourceId);
  if (!provider.listLexicons) {
    throw new DownloadError(
      DOWNLOAD_ERROR_CODES.SOURCE_LIST_FAILED,
      `Source ${sourceId} does not publish lexicons`,
      { source: sourceId }
    );
  }

  const ttl = options?.cacheTtlMinutes ?? CACHE_TTL_MINUTES;
  const cached = await loadCache(sourceId);
  if (!options?.forceRefresh && cached && isFresh(cached, ttl)) {
    return cached.lexicons;
  }

  const ctx = buildSourceFetchContext(sourceId, provider, {
    signal: options?.signal,
    requestPolicy: { retries: 0 },
  });
  const lexicons: LexiconMeta[] = [];
  for (const entry of await provider.listLexicons(ctx)) {
    const info = parseLexiconFileName(entry.fileName);
    if (!info) continue;
    lexicons.push({
      fileName: entry.fileName,
      sourceId,
      languageId: info.languageId,
      ...(info.language ? { language: info.language } : {}),
      ...(info.region ? { region: info.region } : {}),
      url: entry.url,
      ...(entry.bytes != null ? { bytes: entry.bytes } : {}),
      ...(entry.sha256 ? { sha256: entry.sha256.toLowerCase() } : {}),
    });
  }
  lexicons.sort((a, b) => a.fileName.localeCompare(b.fileName));

  const payload: LexiconCachePayload = {
    lastUpdated: new Date().toISOString(),
    sourceId,
    lexicons,
  };
  await writeTextFile(getLexiconCachePath(sourceId), JSON.stringify(payload));
  memoryCache.set(sourceId, payload);
  return lexicons;
}

/** When the lexicon catalog of a source was last fetched. */
export async function getLexiconsCacheStatus(
  options?: LexiconCatalogOptions
): Promise<CacheStatus> {
  const sourceId = resolveLexiconSourceId(options?.source);
  const cached = await loadCache(sourceId);
  return { lastUpdated: cached?.lastUpdated ?? null, source: 'cache' };
}

/** Catalog entry for `fileName`, refreshing once when the cached catalog lacks it. */
export async function findLexicon(
  fileName: string,
  options: RefreshLexiconsOptions
): Promise<LexiconMeta | null> {
  const sourceId = resolveLexiconSourceId(options.source);
  const inList = (list: LexiconMeta[]) =>
    list.find((lexicon) => lexicon.fileName === fileName) ?? null;

  const cached = inList(await listLexicons({ source: sourceId }));
  if (cached) return cached;
  // A lexicon published after the cache was written; ask the source once.
  return inList(
    await refreshLexicons({
      source: sourceId,
      forceRefresh: true,
      signal: options.signal,
    })
  );
}

/** @internal test hook */
export function clearLexiconMemoryCache(): void {
  memoryCache.clear();
}
