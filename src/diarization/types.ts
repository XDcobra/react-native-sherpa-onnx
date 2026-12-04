import type { FileSource } from '../fileio/types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type {
  OfflineSegmentBufferIdSource,
  OfflineSegmentBufferRef,
} from '../segmentbuffer/types';
import type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';

export {
  DETECTION_SOURCES,
  isDetectionSource,
  type DetectionSource,
  type DetectedModelEntry,
  type DiarizationDetectModelResult,
  type ModelDetectResultBase,
} from '../types/modelDetect';

export type DiarizationConcreteModelType = 'pyannote' | 'reverb' | 'sortformer';

export type DiarizationModelType = DiarizationConcreteModelType | 'auto';

export const DIARIZATION_MODEL_TYPES: readonly DiarizationModelType[] = [
  'pyannote',
  'reverb',
  'sortformer',
  'auto',
] as const;

export const DiarizationErrorCode = {
  /** A method was called after `destroy()`. */
  DESTROYED: 'DIARIZATION_DESTROYED',
  INVALID_ARGUMENT: 'DIARIZATION_INVALID_ARGUMENT',
  INIT_FAILED: 'DIARIZATION_INIT_FAILED',
  NOT_INITIALIZED: 'DIARIZATION_NOT_INITIALIZED',
  CANCELLED: 'DIARIZATION_CANCELLED',
  BUFFER_NOT_FOUND: 'DIARIZATION_BUFFER_NOT_FOUND',
  /** Streaming runtime failure (feed / flush inference, pipeline start). */
  FAILED: 'DIARIZATION_FAILED',
  /**
   * A run failed under an execution provider other than cpu (Core ML, NNAPI,
   * XNNPACK, ...). `error.userInfo.provider` names it; re-create the engine
   * with `provider: 'cpu'` to continue.
   */
  PROVIDER_FAILED: 'DIARIZATION_PROVIDER_FAILED',
  /** Native ran out of memory (offline run, or the streaming pipeline stops with it). */
  OUT_OF_MEMORY: 'DIARIZATION_OUT_OF_MEMORY',
} as const;

import type { QuantizationPreference } from '../download/types';
import type { ExecutionProvider } from '../provider';

export interface DiarizationSegmentationOptions {
  modelSource: FileSource;
  quantization?: QuantizationPreference;
  /** Hop as fraction of window; 0 or omitted → 0.1 */
  windowShiftRatio?: number;
}

export interface DiarizationEmbeddingOptions {
  modelSource: FileSource;
  quantization?: QuantizationPreference;
}

export interface DiarizationClusteringOptions {
  /** When > 0, threshold is ignored. */
  numClusters?: number;
  /** Cosine-dissimilarity threshold when numClusters is unset/≤0. Default 0.5 */
  threshold?: number;
  /**
   * When true, each segment includes silhouette-based `confidence` in [-1, 1].
   * Default **false** (upstream `compute_confidence` parity).
   */
  computeConfidence?: boolean;
}

export interface DiarizationInitializeOptions {
  segmentation: DiarizationSegmentationOptions;
  embedding: DiarizationEmbeddingOptions;
  clustering?: DiarizationClusteringOptions;
  /** Drop speaker turns shorter than this, in ms (default 300). */
  minDurationOnMs?: number;
  /** Merge same-speaker gaps up to this, in ms (default 500). */
  minDurationOffMs?: number;
  numThreads?: number;
  /**
   * Execution provider (default `'cpu'`). Init steps per provider and iOS
   * version (Core ML: ML Program on iOS 17+, NeuralNetwork below): see
   * `ExecutionProvider` in `react-native-sherpa-onnx/provider`.
   */
  provider?: string;
  debug?: boolean;
}

/** Stage of an offline diarize run reported in {@link DiarizationProgress}. */
export type DiarizationProgressPhase =
  | 'segmentation'
  | 'embedding'
  | 'clustering';

/**
 * Progress of {@link DiarizationEngine.diarize}. `fraction` covers the whole
 * run (0..1); `currentSegment` / `totalSegments` count the steps of `phase`
 * (segmentation windows, speaker embeddings, then one clustering step).
 */
export interface DiarizationProgress extends OrchestrationProgress {
  /** Stage of the run. Omitted on the final event. */
  phase?: DiarizationProgressPhase;
}

export interface DiarizeOptions {
  /**
   * Progress while native code runs: per segmentation window, per speaker
   * embedding and for clustering (at most about one event per percent),
   * then a final event with `fraction: 1`.
   */
  onProgress?: (progress: DiarizationProgress) => void;
  signal?: AbortSignal;
  includeOverlap?: boolean;
}

export interface DiarizeResult {
  status: 'complete' | 'cancelled';
  numSpeakers: number;
  segmentCount: number;
  sampleRate: number;
  processingTimeMs: number;
  speakersPerFrame?: number[];
  /** Speaker turns; times in µs from the start of the input. */
  segments?: Array<{
    startUs: number;
    endUs: number;
    speaker: number;
    /** Present when `clustering.computeConfidence` was enabled. Range [-1, 1]. */
    confidence?: number;
  }>;
}

export interface DiarizationReclusterOptions {
  numClusters?: number;
  threshold?: number;
  /** Override session confidence flag for this recluster. Default: keep prior. */
  computeConfidence?: boolean;
}

export interface DiarizationClusterEmbedding {
  speaker: number;
  embedding: Float32Array;
}

/** Duck-typed SID (or any gallery) used by {@link mapDiarizationToNames}. */
export type DiarizationNameSearch = {
  search(
    embedding: Float32Array,
    options?: { threshold?: number }
  ): Promise<string | null>;
};

export type MapDiarizationToNamesOptions = {
  /** Cosine similarity threshold in `[0, 1]`. Default `0.5`. */
  threshold?: number;
  /**
   * Stops the call. Checked before each name search and before each page of
   * segments is read. On abort the promise rejects with `code:
   * 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`).
   */
  signal?: AbortSignal;
};

export type NamedDiarizationSpan = {
  startSample: number;
  endSample: number;
  sampleRate: number;
  /** The span in µs (from its samples). */
  startUs: number;
  endUs: number;
  clusterId: number;
  name: string | null;
};

export type MapDiarizationToNamesResult = {
  clusterToName: Map<number, string | null>;
  timeline: NamedDiarizationSpan[];
};

export interface DiarizationEngine {
  readonly instanceId: string;
  /**
   * The execution provider the engine was created with: the step of the init
   * fallback that won (the requested `provider`, or `'cpu'`). See
   * `ExecutionProvider`.
   */
  readonly executionProvider: ExecutionProvider;
  readonly sampleRate: number;
  /**
   * Cluster speakers in offline audio and write spans into `segmentOut`.
   * @throws {Error} `DIARIZATION_INVALID_ARGUMENT` — buffers or options are invalid.
   * @throws {Error} `DIARIZATION_CANCELLED` (`name: 'AbortError'`) — `options.signal` aborted before or during the call. A cancel without the signal (`cancelDiarization`) resolves with `status: 'cancelled'`.
   * @throws {Error} `DIARIZATION_FAILED` — native diarize failed.
   * @throws {Error} `DIARIZATION_BUFFER_NOT_FOUND` — audio or segment buffer is unknown.
   * @throws {Error} `DIARIZATION_NOT_INITIALIZED` — engine is not initialized.
   * @throws {Error} `DIARIZATION_OUT_OF_MEMORY` — native ran out of memory (try a larger `segmentation.windowShiftRatio` or shorter audio before retrying).
   */
  diarize(
    audioIn: OfflineAudioBufferIdSource,
    segmentOut: OfflineSegmentBufferIdSource | OfflineSegmentBufferRef,
    options?: DiarizeOptions
  ): Promise<DiarizeResult>;
  /**
   * Re-run clustering on the last diarize result.
   * @throws {Error} `DIARIZATION_INVALID_ARGUMENT` — recluster options are invalid.
   * @throws {Error} `DIARIZATION_FAILED` — native recluster failed.
   * @throws {Error} `DIARIZATION_NOT_INITIALIZED` — engine is not initialized.
   */
  recluster(options?: DiarizationReclusterOptions): Promise<DiarizeResult>;
  /**
   * Return per-cluster embeddings from the last diarize.
   * @throws {Error} `DIARIZATION_FAILED` — native embedding read failed.
   * @throws {Error} `DIARIZATION_NOT_INITIALIZED` — engine is not initialized.
   */
  getClusterEmbeddings(): Promise<DiarizationClusterEmbedding[]>;
  destroy(): Promise<void>;
}
