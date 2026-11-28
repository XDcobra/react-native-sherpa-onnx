import { DownloadError, DOWNLOAD_ERROR_CODES } from './errors';
import { sourceFetch } from './fetch';
import type { GitHubReleaseAsset } from './github-common';
import type { SourceFetchContext } from './types';

/**
 * Assets of one or more release tags, de-duplicated by asset name (the first
 * tag wins). The first tag is required; a failing continuation tag is skipped
 * so a missing or unreachable one does not hide the primary list, except for
 * an authentication failure, which is always raised.
 */
export async function fetchReleaseAssets(
  tags: readonly string[],
  makeTagUrl: (tag: string) => string,
  ctx: SourceFetchContext
): Promise<GitHubReleaseAsset[]> {
  const seen = new Set<string>();
  const out: GitHubReleaseAsset[] = [];
  for (let i = 0; i < tags.length; i++) {
    let assets: unknown[] = [];
    try {
      const { response } = await sourceFetch(makeTagUrl(tags[i]!), ctx);
      const body = (await response.json()) as { assets?: unknown[] };
      assets = Array.isArray(body.assets) ? body.assets : [];
    } catch (error) {
      const authFailed =
        error instanceof DownloadError &&
        error.code === DOWNLOAD_ERROR_CODES.SOURCE_AUTH_FAILED;
      if (i === 0 || authFailed) {
        throw error;
      }
      continue;
    }
    for (const asset of assets as GitHubReleaseAsset[]) {
      if (!asset?.name || seen.has(asset.name)) continue;
      seen.add(asset.name);
      out.push(asset);
    }
  }
  return out;
}
