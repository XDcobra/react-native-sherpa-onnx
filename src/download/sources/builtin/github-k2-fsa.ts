import { getCategoryTags } from '../../paths';
import { ModelCategory } from '../../types';
import { DownloadError, DOWNLOAD_ERROR_CODES } from '../errors';
import { sourceFetch } from '../fetch';
import {
  buildSourceLexiconsFromGithubReleaseAssets,
  buildSourceModelsFromGithubReleaseAssets,
  parseChecksumTxt,
} from '../github-common';
import { fetchReleaseAssets } from '../github-release-assets';
import type { SourceProvider } from '../types';

const DEFAULT_BASE = 'https://api.github.com/repos/k2-fsa/sherpa-onnx';

function makeTagUrl(baseUrl: string, tag: string): string {
  return `${baseUrl.replace(/\/$/, '')}/releases/tags/${tag}`;
}

function makeChecksumUrl(baseUrl: string, tag: string): string {
  const ownerAndRepo = baseUrl
    .replace(/^https:\/\/api\.github\.com\/repos\//, '')
    .replace(/\/$/, '');
  return `https://github.com/${ownerAndRepo}/releases/download/${tag}/checksum.txt`;
}

export const githubK2FsaProvider: SourceProvider = {
  id: 'github_k2_fsa',
  label: 'GitHub · k2-fsa/sherpa-onnx',
  supportsCategory(category) {
    return (
      category !== ModelCategory.Alignment && category !== ModelCategory.Ocr
    );
  },
  async listModels(category, ctx) {
    const base = ctx.baseUrl ?? DEFAULT_BASE;
    const assets = await fetchReleaseAssets(
      getCategoryTags(category),
      (tag) => makeTagUrl(base, tag),
      ctx
    );
    return buildSourceModelsFromGithubReleaseAssets(category, assets);
  },
  async listLexicons(ctx) {
    const base = ctx.baseUrl ?? DEFAULT_BASE;
    const assets = await fetchReleaseAssets(
      getCategoryTags(ModelCategory.Tts),
      (tag) => makeTagUrl(base, tag),
      ctx
    );
    return buildSourceLexiconsFromGithubReleaseAssets(assets);
  },
  async getChecksums(category, ctx) {
    const base = ctx.baseUrl ?? DEFAULT_BASE;
    // One release holds at most 1000 assets, so a category can span several tags (QNN does);
    // each tag has its own checksum.txt and the lists are merged.
    const tags = getCategoryTags(category);
    const merged = new Map<string, string>();
    let found = 0;
    for (const tag of tags) {
      let response: Response;
      try {
        response = (await sourceFetch(makeChecksumUrl(base, tag), ctx))
          .response;
      } catch (error) {
        if (
          error instanceof DownloadError &&
          error.code === DOWNLOAD_ERROR_CODES.SOURCE_AUTH_FAILED
        ) {
          throw error;
        }
        continue;
      }
      found += 1;
      for (const [name, hash] of parseChecksumTxt(await response.text())) {
        merged.set(name, hash);
      }
    }
    return found === 0 ? undefined : merged;
  },
  defaultHeaders() {
    return {
      Accept: 'application/vnd.github+json',
    };
  },
};
