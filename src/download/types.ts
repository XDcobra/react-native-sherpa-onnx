import type { DownloadErrorCode } from './sources/errors';
import type { SourceAssetEntry, SourceAssetLayout } from './sources/types';

export enum ModelCategory {
  Tts = 'tts',
  Stt = 'stt',
  Vad = 'vad',
  Punctuation = 'punctuation',
  Diarization = 'diarization',
  Enhancement = 'enhancement',
  Separation = 'separation',
  SpeakerEmbedding = 'speakerEmbedding',
  Qnn = 'qnn',
  Alignment = 'alignment',
  Ocr = 'ocr',
  LanguageId = 'languageId',
  Kws = 'kws',
  AudioTagging = 'audioTagging',
}

export type QuantizationPreference =
  | 'auto'
  | 'int8'
  | 'fp16'
  | 'int4'
  | 'uint8'
  | 'fp32'
  | 'bf16'
  | 'q8'
  | 'q4f16';

export type Quantization =
  | 'int8'
  | 'int8-quantized'
  | 'fp16'
  | 'int4'
  | 'uint8'
  | 'fp32'
  | 'bf16'
  | 'q8'
  | 'q4f16'
  | 'unknown';
export type SizeTier = 'tiny' | 'small' | 'medium' | 'large' | 'unknown';

export type ModelMeta = {
  id: string;
  displayName: string;
  sourceId: string;
  layout: SourceAssetLayout;
  assets: SourceAssetEntry[];
  /**
   * Files the pack does not ship, published by the source as separate assets (for example
   * an English lexicon). The download puts them into the model directory after the assets.
   */
  supplements?: SourceAssetEntry[];
  /** Total download size: every asset plus every supplement. */
  bytes: number;
  sha256?: string;
  category: ModelCategory;
  /** Primary kind from native name-only detect at registry refresh. */
  modelType?: string;
  /** Normalized primary language hints (mostly ISO 639-1), not raw release-id tokens. */
  languages?: string[];
  quantization?: Quantization;
  sizeTier?: SizeTier;
  /** Online/live-capable layout (STT, punctuation CNN, enhancement streaming, etc.). */
  isStreaming?: boolean;
  /** QNN binary ASR pack (ModelCategory.Qnn only). */
  supportsQnn?: boolean;
  /** RKNN/Ascend/CANN etc.; excluded from generic STT catalog surfaces. */
  isHardwareSpecificUnsupported?: boolean;
};

export type ProgressPhase =
  | 'downloading'
  | 'extracting'
  /** Archive entries are being skipped to reach the resume point (same byte/percent semantics as extracting). */
  | 'extracting_resume_skipping';

export type Progress = {
  bytesProcessed: number;
  totalBytes: number;
  percent: number;
  phase: ProgressPhase;
  /** When native reports it: 0-based archive entry ordinal for this extract pass. */
  archiveEntryIndex?: number;
  /** 0-based index of the asset currently being downloaded (multi-asset layouts). */
  assetIndex?: number;
  /** Total assets in a multi-asset model layout. */
  assetCount?: number;
  speed?: number;
  eta?: number;
};

/** True for any in-progress extraction phase (unpacking or resume skip scan). */
export function isActiveExtractionPhase(
  phase: ProgressPhase
): phase is 'extracting' | 'extracting_resume_skipping' {
  return phase === 'extracting' || phase === 'extracting_resume_skipping';
}

export type DownloadResult = {
  modelId: string;
  localPath: string;
};

export type DownloadState = {
  modelId: string;
  category: ModelCategory;
  phase: ProgressPhase;
  startedAt: string;
  downloadPath: string;
  layout: SourceAssetLayout;
  model: ModelMeta;
  bytesDownloaded?: number;
  totalBytes?: number;
};

/** Step of the post-download processing that failed. */
export type DownloadFailedStep =
  | 'extract'
  | 'checksum'
  | 'validate'
  | 'supplements'
  | 'finalize';

/**
 * Where a resume or retry continues. `download` starts over (for a failure, the failed
 * files are already removed); `finish` keeps the extracted model and only fetches the
 * supplement files and writes the ready marker.
 */
export type DownloadResumeFrom = 'download' | 'finish';

/** A download whose post-download processing failed. Nothing retries it by itself. */
export type FailedDownload = {
  modelId: string;
  sourceId: string;
  category: ModelCategory;
  phase: 'failed';
  model: ModelMeta;
  failedStep: DownloadFailedStep;
  errorCode: DownloadErrorCode;
  message: string;
  retryFrom: DownloadResumeFrom;
  /** ISO timestamp. */
  failedAt: string;
};

/**
 * A download that was paused or interrupted; resumable. `resumeFrom: 'finish'` means it
 * was paused while the supplement files were fetched: the model is already extracted
 * and a resume only finishes the install.
 */
export type InterruptedDownload = {
  modelId: string;
  category: ModelCategory;
  phase: 'downloading';
  resumeFrom: DownloadResumeFrom;
  startedAt: string;
  downloadPath: string;
  model: ModelMeta;
  bytesDownloaded?: number;
  totalBytes?: number;
};

/** Entry of `getIncompleteDownloads`; discriminate on `phase`. */
export type IncompleteDownload = InterruptedDownload | FailedDownload;

export type ExtractionState = {
  modelId: string;
  category: ModelCategory;
  phase: 'extracting';
  startedAt: string;
  archivePath: string;
  modelDir: string;
  model: ModelMeta;
  lastEntryIndex?: number;
  lastEntryPath?: string;
};

export type DownloadProgressListener = (
  category: ModelCategory,
  modelId: string,
  progress: Progress
) => void;

export type ModelsListUpdatedListener = (
  category: ModelCategory,
  models: ModelMeta[]
) => void;

export type ModelManifest = {
  downloadedAt: string;
  lastUsed?: string;
  model: ModelMeta;
  sizeOnDisk?: number;
};

export type ModelWithMetadata = {
  model: ModelMeta;
  downloadedAt: string;
  lastUsed: string | null;
  sizeOnDisk?: number;
  status:
    | 'ready'
    | 'downloading'
    | 'extracting'
    | 'extracting_resume_skipping'
    | 'failed';
  progress?: number;
};

export type ChecksumMismatchReason =
  | 'DOWNLOAD_CHECKSUM_MISMATCH'
  | 'DOWNLOAD_CHECKSUM_FAILED';

export type ChecksumMismatchInfo = {
  category: ModelCategory;
  modelId: string;
  filePath: string;
  expected?: string;
  actual?: string;
  reason: ChecksumMismatchReason;
};

export type CachePayload<T extends ModelMeta = ModelMeta> = {
  lastUpdated: string;
  models: T[];
};

export type CacheStatus = {
  lastUpdated: string | null;
  source: 'cache' | 'remote';
};

export type SourceSelectorOptions = {
  source?: string | 'default';
};

export type DownloadOptions = SourceSelectorOptions & {
  onProgress?: (progress: Progress) => void;
  signal?: AbortSignal;
  overwrite?: boolean;
  verifyChecksum?: boolean;
  onChecksumMismatch?: (info: ChecksumMismatchInfo) => Promise<boolean>;
  deleteArchiveAfterExtract?: boolean;
  /**
   * Archive integrity probe before extract (JS + native). Default `true`;
   * pass `false` only when you already verified the file.
   */
  enableIntegrityProbe?: boolean;
  /**
   * When false, native Android extraction progress notifications are suppressed.
   * Use when the host app shows its own unified download notification.
   */
  showExtractionNotifications?: boolean;
};

export type ExtractOptions = Omit<DownloadOptions, 'overwrite'>;

export class PauseError extends Error {
  public readonly category: ModelCategory;
  public readonly modelId: string;

  constructor(
    category: ModelCategory,
    modelId: string,
    message = 'Operation paused'
  ) {
    super(message);
    this.name = 'PauseError';
    this.category = category;
    this.modelId = modelId;
  }
}

export function isPauseError(error: unknown): error is PauseError {
  return error instanceof Error && error.name === 'PauseError';
}
