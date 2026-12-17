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
  /** A blank instance id, an init option that is not usable, or a malformed input. */
  INVALID_ARGUMENT: 'DIARIZATION_INVALID_ARGUMENT',
  INIT_FAILED: 'DIARIZATION_INIT_FAILED',
  /**
   * No usable engine for the instance id: never initialized, destroyed, or its re-init failed
   * (the id stays registered without an engine until an init succeeds or it is destroyed).
   */
  INSTANCE_NOT_FOUND: 'DIARIZATION_INSTANCE_NOT_FOUND',
  /**
   * An init of the same instance id already runs, or a running use of its engine did not end
   * within the wait of a re-init: nothing was released or loaded, the engine is still usable. A
   * destroy is never busy.
   */
  INSTANCE_BUSY: 'DIARIZATION_INSTANCE_BUSY',
  CANCELLED: 'DIARIZATION_CANCELLED',
  BUFFER_NOT_FOUND: 'DIARIZATION_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'DIARIZATION_BUFFER_KIND_MISMATCH',
  /** An offline run's audio input buffer holds no samples. */
  BUFFER_EMPTY: 'DIARIZATION_BUFFER_EMPTY',
  /** A streaming pipeline start was given a live audio or segment buffer that is already finalized. */
  BUFFER_NOT_RECORDING: 'DIARIZATION_BUFFER_NOT_RECORDING',
  /**
   * A pipeline start found a running pipeline of this engine that did not stop within the
   * replace wait (it keeps the engine).
   */
  PIPELINE_ALREADY_RUNNING: 'DIARIZATION_PIPELINE_ALREADY_RUNNING',
  SAMPLE_RATE_MISMATCH: 'DIARIZATION_SAMPLE_RATE_MISMATCH',
  /** Streaming runtime failure (feed / flush inference, pipeline start). */
  FAILED: 'DIARIZATION_FAILED',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'DIARIZATION_PROVIDER_FAILED',
  /** Native ran out of memory (offline run, or the streaming pipeline stops with it). */
  OUT_OF_MEMORY: 'DIARIZATION_OUT_OF_MEMORY',
  DESTROY_FAILED: 'DIARIZATION_DESTROY_FAILED',
  DETECT_FAILED: 'DIARIZATION_DETECT_FAILED',
  INFERENCE_FAILED: 'DIARIZATION_INFERENCE_FAILED',
  INTERNAL_ERROR: 'DIARIZATION_INTERNAL_ERROR',
  METADATA_READ_FAILED: 'DIARIZATION_METADATA_READ_FAILED',
  MODEL_LOAD_FAILED: 'DIARIZATION_MODEL_LOAD_FAILED',
} as const;

export type DiarizationErrorCode =
  (typeof DiarizationErrorCode)[keyof typeof DiarizationErrorCode];

import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

export interface DiarizationSegmentationOptions {
  modelSource: FileSource;
  quantization?: QuantizationPreference;
  /** Hop as fraction of the window, in [0, 1]; 0 takes the default. Default: 0.1 */
  windowShiftRatio?: number;
}

export interface DiarizationEmbeddingOptions {
  modelSource: FileSource;
  quantization?: QuantizationPreference;
}

export interface DiarizationClusteringOptions {
  /** When > 0, threshold is ignored (whole number; below 1 clusters by threshold). Default: -1 */
  numClusters?: number;
  /** Cosine-dissimilarity threshold when numClusters is unset/≤0. Default: 0.5 */
  threshold?: number;
  /**
   * When true, each segment includes silhouette-based `confidence` in [-1, 1].
   * Upstream `compute_confidence` parity. Default: false
   */
  computeConfidence?: boolean;
  /**
   * Minimum share of the segmentation window an embedding must have as clean (single-speaker)
   * speech to take part in the clustering, in [0, 1]. Embeddings below it are assigned to the
   * nearest cluster instead. 0 clusters every embedding. Default: 0.2
   */
  minActiveRatio?: number;
}

export interface DiarizationInitializeOptions {
  segmentation: DiarizationSegmentationOptions;
  embedding: DiarizationEmbeddingOptions;
  clustering?: DiarizationClusteringOptions;
  /** Drop speaker turns shorter than this, in ms. Default: 300 */
  minDurationOnMs?: number;
  /** Merge same-speaker gaps up to this, in ms. Default: 500 */
  minDurationOffMs?: number;
  /** Inference threads (whole number, below 1 = the default). Default: 1 */
  numThreads?: number;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  /** Native debug logging. Default: false */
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
  status: 'complete';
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
   * The engine has two models, the segmentation model and the speaker embedding model,
   * and the `provider` request is tried for each of them. `executionProvider` is the
   * provider of the created segmentation attempt when it is not `'cpu'`, else that of the
   * created embedding attempt, as a bare name (`'coreml'` for `'coreml:<file>'`). Each
   * model's own provider is in `providerAttempts`. See `ExecutionProvider`.
   */
  readonly executionProvider: ExecutionProvider;
  /**
   * The attempts of both models, in the order they ran (segmentation first), each with
   * its `model` (`'segmentation'` or `'embedding'`). For each model the last attempt
   * created it. A shared embedding model that another engine already created reports
   * the attempts that created it. See `ProviderRequest`.
   */
  readonly providerAttempts: readonly ProviderAttempt[];
  readonly sampleRate: number;
  /**
   * Cluster speakers in offline audio and write spans into `segmentOut`.
   * @throws {Error} `DIARIZATION_INVALID_ARGUMENT` — buffers or options are invalid.
   * @throws {Error} `DIARIZATION_CANCELLED` (`name: 'AbortError'`) — `options.signal` aborted before or during the call. A `destroy()` or re-init of the instance during the run rejects with `DIARIZATION_CANCELLED` too.
   * @throws {Error} `DIARIZATION_FAILED` — native diarize failed.
   * @throws {Error} `DIARIZATION_BUFFER_NOT_FOUND` — audio or segment buffer is unknown.
   * @throws {Error} `DIARIZATION_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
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
   * @throws {Error} `DIARIZATION_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
   */
  recluster(options?: DiarizationReclusterOptions): Promise<DiarizeResult>;
  /**
   * Return per-cluster embeddings from the last diarize.
   * @throws {Error} `DIARIZATION_FAILED` — native embedding read failed.
   * @throws {Error} `DIARIZATION_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
   */
  getClusterEmbeddings(): Promise<DiarizationClusterEmbedding[]>;
  destroy(): Promise<void>;
}
