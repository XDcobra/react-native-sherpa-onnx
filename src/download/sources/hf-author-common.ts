import {
  detectModelsBatch,
  detectModelResultMatchesCategory,
  type DetectModelMatchedResult,
  type DetectModelResult,
} from '../../detect';
import { categoryUsesCatalogDetect } from '../catalogDetectCategories';
import type { CatalogDetectHint } from '../catalogHints';
import { assertSafeAssetRelativePath } from '../paths';
import { ModelCategory, type Quantization, type SizeTier } from '../types';
import { sdkError } from '../../sdkError';
import { DownloadTaskErrorCode } from './errors';
import type { SourceAssetEntry, SourceModel } from './types';
import { deriveDisplayName } from './github-common';
import { isEspeakDataPath } from './espeak-rules';

function matchedResultToCatalogHint(
  result: DetectModelMatchedResult
): CatalogDetectHint {
  return {
    modelType: result.modelType,
    languages: [...result.languages],
    quantization: result.quantization as Quantization,
    sizeTier: result.sizeTier as SizeTier,
    isStreaming: result.isStreaming,
    ...(result.isHardwareSpecificUnsupported === true
      ? { isHardwareSpecificUnsupported: true }
      : {}),
  };
}

function applyCatalogHint(
  model: SourceModel,
  hint: CatalogDetectHint,
  options?: { supportsQnn?: boolean }
): SourceModel {
  return {
    ...model,
    modelType: hint.modelType,
    languages: [...hint.languages],
    quantization: hint.quantization as Quantization,
    sizeTier: hint.sizeTier as SizeTier,
    isStreaming: hint.isStreaming,
    ...(options?.supportsQnn === true ? { supportsQnn: true } : {}),
    ...(hint.isHardwareSpecificUnsupported === true
      ? { isHardwareSpecificUnsupported: true }
      : {}),
  };
}

export type BuildHuggingFaceSourceModelsOptions = {
  owner: string;
  /**
   * Resolve download assets for one repo. GitHub releases embed URLs in the
   * release payload; HF folder repos need a siblings lookup — callers may
   * return cached assets, fetch remotely, or a minimal placeholder until download.
   */
  resolveAssets: (
    fullRepo: string,
    repoName: string
  ) => Promise<SourceAssetEntry[]>;
  /**
   * When set, skips an internal {@link detectModelsBatch} call. Length must match
   * `repoNames` order (one result per repo).
   */
  detectResults?: readonly DetectModelResult[];
};

/**
 * Build HF author source models using unified {@link detectModelsBatch} category
 * resolution (single native detect pass per repo).
 */
export async function buildHuggingFaceSourceModels(
  category: ModelCategory,
  repoNames: Iterable<string>,
  options: BuildHuggingFaceSourceModelsOptions
): Promise<SourceModel[]> {
  const repoNameList = [...repoNames];
  if (
    options.detectResults &&
    options.detectResults.length !== repoNameList.length
  ) {
    throw sdkError(
      DownloadTaskErrorCode.INVALID_ARGUMENT,
      'detectResults must contain one result per repository.'
    );
  }
  const detectResults =
    options.detectResults ??
    (categoryUsesCatalogDetect(category) && repoNameList.length > 0
      ? await detectModelsBatch(
          repoNameList.map((repoName) => ({ assetName: repoName }))
        )
      : []);

  const models: SourceModel[] = [];

  for (let index = 0; index < repoNameList.length; index += 1) {
    const repoName = repoNameList[index]!;
    const detect = detectResults[index];

    if (
      categoryUsesCatalogDetect(category) &&
      (!detect?.matched ||
        !detectModelResultMatchesCategory(category, detect) ||
        detect.isHardwareSpecificUnsupported === true)
    ) {
      continue;
    }

    const fullRepo = `${options.owner}/${repoName}`;
    const assets = await options.resolveAssets(fullRepo, repoName);
    if (assets.length === 0) {
      continue;
    }

    const bytes = assets.reduce((sum, asset) => sum + (asset.bytes ?? 0), 0);
    const base: SourceModel = {
      id: repoName,
      displayName: deriveDisplayName(repoName),
      category,
      layout: {
        kind: 'folder',
        format: 'none',
        extract: false,
      },
      assets,
      bytes,
    };

    const enriched =
      detect?.matched === true
        ? applyCatalogHint(base, matchedResultToCatalogHint(detect), {
            supportsQnn: detect.supportsQnn === true,
          })
        : base;

    if (enriched.isHardwareSpecificUnsupported === true) {
      continue;
    }

    models.push(enriched);
  }

  return models;
}

export function getHuggingFaceFileUrl(
  fullRepo: string,
  revision: string,
  relativePath: string
): string {
  const repoParts = fullRepo.split('/');
  if (
    repoParts.length !== 2 ||
    repoParts.some(
      (part) => !/^[\w.-]+$/.test(part) || part === '.' || part === '..'
    ) ||
    revision.trim().length === 0 ||
    revision === '.' ||
    revision === '..'
  ) {
    throw sdkError(
      DownloadTaskErrorCode.INVALID_ARGUMENT,
      'Expected a Hugging Face repository (owner/name) and a revision.'
    );
  }
  assertSafeAssetRelativePath(relativePath);
  const pathParts = relativePath.split('/');
  if (
    relativePath.includes('\\') ||
    pathParts.some((part) => part === '' || part === '.')
  ) {
    throw sdkError(
      DownloadTaskErrorCode.INVALID_ARGUMENT,
      'Expected a repository-relative file path with nonempty components.'
    );
  }
  const encoded = pathParts.map((part) => encodeURIComponent(part)).join('/');
  return `https://huggingface.co/${fullRepo}/resolve/${encodeURIComponent(
    revision
  )}/${encoded}`;
}

/** Paths included when building HF folder download asset lists. */
export function isIncludedHfModelPath(relativePath: string): boolean {
  const normalized = relativePath
    .trim()
    .replace(/\\/g, '/')
    .replace(/^\/+/, '');
  if (!normalized || normalized.endsWith('/')) {
    return false;
  }
  // Keep full repo file trees for HF folder models, but avoid VCS metadata paths and
  // the leftover espeak-ng-data/** of packs built for espeak-ng: the SDK does not read
  // it (detect/init ignore that directory) and it is GPL data. A folder pack gets no
  // supplements, so nothing needs the directory as a marker.
  if (normalized.startsWith('.git/') || isEspeakDataPath(normalized)) {
    return false;
  }
  return true;
}

export type HuggingFaceFile = {
  rfilename?: string;
  size?: number;
  lfs?: {
    size?: number;
    sha256?: string;
    oid?: string;
  };
};

export function buildHuggingFaceFolderAssets(
  fullRepo: string,
  revision: string,
  files: readonly HuggingFaceFile[]
): SourceAssetEntry[] {
  const assets: SourceAssetEntry[] = [];

  for (const file of files) {
    const relativePath = file.rfilename;
    if (!relativePath || !isIncludedHfModelPath(relativePath)) {
      continue;
    }

    assets.push({
      relativePath,
      url: getHuggingFaceFileUrl(fullRepo, revision, relativePath),
      bytes:
        typeof file.lfs?.size === 'number'
          ? file.lfs.size
          : typeof file.size === 'number'
          ? file.size
          : undefined,
      sha256:
        typeof file.lfs?.sha256 === 'string'
          ? file.lfs.sha256.toLowerCase()
          : typeof file.lfs?.oid === 'string'
          ? file.lfs.oid.toLowerCase()
          : undefined,
    });
  }

  return assets;
}

export {
  filterHfRepoNamesForCategory,
  isHfRepoNameSupportedForCategory,
} from './hf-author-filter';
