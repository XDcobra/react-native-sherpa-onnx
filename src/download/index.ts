export {
  ModelCategory,
  PauseError,
  isPauseError,
  type CacheStatus,
  type ChecksumMismatchInfo,
  type ChecksumMismatchReason,
  type DownloadOptions,
  type DownloadProgressListener,
  type DownloadFailedStep,
  type DownloadResult,
  type DownloadResumeFrom,
  type DownloadState,
  type ExtractOptions,
  type ExtractionState,
  type FailedDownload,
  type IncompleteDownload,
  type InterruptedDownload,
  type ModelMeta,
  type ModelWithMetadata,
  type ModelsListUpdatedListener,
  type Progress,
  type ProgressPhase,
  isActiveExtractionPhase,
  type Quantization,
  type QuantizationPreference,
  type SizeTier,
} from './types';

export {
  subscribeDownloadProgress as onProgress,
  subscribeModelsListUpdated as onModelsListUpdated,
} from './downloadEvents';

export { CATALOG_DERIVATION_REVISION } from './catalogDerivation';
export { qnnReleaseMatchesDevice, type QnnRelease } from './qnnRelease';

export {
  listModels,
  refreshModels,
  getModelsCacheStatus,
  getModelById,
  type RefreshModelsOptions,
} from './registry';

export {
  listDownloadedModels,
  isModelDownloaded,
  getModelPath,
  updateModelLastUsed,
  listDownloadedModelsWithMetadata,
  cleanupLeastRecentlyUsed,
  deleteModel,
  clearModelsCache,
  getStorageBasePath,
} from './localModels';

/** On-disk layout helpers — use these instead of interpolating {@link ModelCategory} enum strings. */
export { getModelsBaseDir, getSourceModelsBaseDir, getModelDir } from './paths';

export {
  configureDownloadManager,
  downloadModel,
  pauseDownload,
  resumeDownload,
  getIncompleteDownloads,
  deleteIncompleteDownload,
  type DownloadManagerConfig,
} from './downloadTask';

export {
  createForegroundDownloadTask,
  cancelForegroundDownload,
  type ForegroundDownloadTask,
} from './foregroundDownload';

export { runAssetIndicesWithConcurrency } from './downloadConcurrency';

export {
  extractModel,
  pauseExtraction,
  resumeExtraction,
  getIncompleteExtractions,
  deleteIncompleteExtraction,
} from './modelExtraction';

export { ensureModel } from './ensureModel';

export {
  buildCatalogHintsMap,
  categoryUsesCatalogDetect,
  type CatalogDetectCategory,
  type CatalogDetectHint,
} from './catalogHints';

export {
  getAssetExtension,
  isAssetSupportedForCategory,
  stripAssetExtension,
} from './sources/github-asset-rules';

export {
  filterLanguageIdWhisperModels,
  isLanguageIdWhisperModelId,
} from './languageIdWhisper';

export {
  buildSourceModelsFromGithubReleaseAssets,
  deriveDisplayName,
  type GitHubReleaseAsset,
} from './sources/github-common';

export {
  filterHfRepoNamesForCategory,
  isHfRepoNameSupportedForCategory,
} from './sources/hf-author-filter';

export {
  buildFolderAssetsFromHfSiblings,
  buildSourceModelsFromHfAuthorRepoNames,
  hfRepoResolveUrl,
  isIncludedHfModelPath,
  type BuildHfAuthorSourceModelsOptions,
  type HfSiblingLike,
} from './sources/hf-author-common';

export { getProtectedKeys } from './protectedModelKeys';

export { purgeAll, type PurgeAllResult } from './bulkPurge';

export { checkDiskSpace, validateChecksum } from './validation';

export {
  resolveHuggingFaceRepoDigests,
  type HfFileDigest,
} from './hfDigestResolve';

export {
  BUILTIN_SOURCE_IDS,
  DOWNLOAD_ERROR_CODES,
  DownloadError,
  buildSourceFetchContext,
  configureSource,
  configureHuggingFaceSource,
  ensureBuiltinSourcesRegistered,
  getDefaultSourceForCategory,
  getHuggingFaceSourceConfig,
  getSource,
  getSourceConfig,
  huggingfaceProvider,
  listBuiltinSources,
  listSources,
  type DownloadErrorCode,
  type DownloadErrorMetadata,
  type BuiltinSourceId,
  SUPPORTED_ARCHIVE_FORMATS,
  type RequestPolicy,
  type SourceConfig,
  type SourceArchiveFormat,
  type SourceAssetEntry,
  type SourceAssetLayout,
  type SourceFetchContext,
  type HuggingFaceRepoSpec,
  type HuggingFaceSourceConfig,
  type SourceFetchOptions,
  type SourceFetchResult,
  type SourceModel,
  type SourceProvider,
  isArchiveLayout,
  isDownloadError,
  isDownloadErrorCode,
  isFolderLayout,
  isPauseCompatibleError,
  isSupportedArchiveFormat,
  registerSource,
  setDefaultSourceForCategory,
  sourceFetch,
  DEFAULT_REQUEST_TIMEOUT_MS,
  assertSupportedLayout,
  assertValidLayoutAssets,
  tryGetSource,
  unregisterSource,
} from './sources';

export * from './lexicons';
export { DownloadTaskErrorCode } from './sources/errors';
