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
  type SourceSelectorOptions,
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
  extractModel,
  pauseExtraction,
  resumeExtraction,
  getIncompleteExtractions,
  deleteIncompleteExtraction,
} from './modelExtraction';

export { ensureModel } from './ensureModel';

export { getProtectedKeys } from './protectedModelKeys';

export { purgeAll, type PurgeAllResult } from './bulkPurge';

export {
  checkDiskSpace,
  type DiskSpaceCheckResult,
  validateChecksum as verifyFileSha256,
  type FileSha256VerificationResult,
} from './validation';
export {
  createForegroundDownloadTask,
  type ForegroundDownloadTask,
} from './foregroundDownload';
export { runDownloadJobs } from './downloadConcurrency';
export { isLanguageIdWhisperModelId as isWhisperLanguageIdModelName } from './languageIdWhisper';
export { deriveDisplayName as formatModelDisplayName } from './sources/github-common';
export {
  buildHuggingFaceFolderAssets,
  buildHuggingFaceSourceModels,
  getHuggingFaceFileUrl,
  type BuildHuggingFaceSourceModelsOptions,
  type HuggingFaceFile,
} from './sources/hf-author-common';

export {
  resolveHuggingFaceRepoDigests,
  type HfFileDigest,
} from './hfDigestResolve';

export {
  BUILTIN_SOURCE_IDS,
  DownloadError,
  buildSourceFetchContext,
  configureSource,
  configureHuggingFaceSource,
  ensureBuiltinSourcesRegistered,
  getDefaultSourceForCategory,
  getHuggingFaceSourceConfig,
  getSource,
  getSourceConfig,
  listBuiltinSources,
  listSources,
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
  tryGetSource,
  unregisterSource,
} from './sources';

export {
  listLexicons,
  refreshLexicons,
  getLexiconsCacheStatus,
  downloadLexicon,
  listDownloadedLexicons,
  getLexiconPath,
  deleteLexicon,
  type DownloadLexiconOptions,
  type DownloadLexiconResult,
  type DownloadedLexicon,
  type LexiconCatalogOptions,
  type LexiconMeta,
  type RefreshLexiconsOptions,
} from './lexicons';

export type { DownloadErrorCode } from './sources/errors';
