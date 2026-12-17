import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import type { LiveOfflinePipelineBaseOptions } from '../livePipeline';
import type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';
import type {
  LiveSegmentBufferIdSource,
  OfflineSegmentBufferIdSource,
} from '../segmentbuffer/types';
import type { SpeakerIdentificationPipelineHandle } from './streamingTypes';
import type { ExecutionProvider, ProviderAttempt } from '../provider';
import type { SpeakerEmbeddingErrorCode } from '../speaker-embedding/customConfig';

export type { OrchestrationProgress };

export type SpeakerIdentificationIdentifyResult = {
  /** Matched enrolled speaker name, or `null` when below threshold / unknown. */
  name: string | null;
};

export type SpeakerIdentificationLabelResult = {
  labeledCount: number;
  unknownCount: number;
};

export type SpeakerIdentificationVerifyResult = {
  matchCount: number;
  mismatchCount: number;
  /** Per speech-span match flags, in span order. */
  matches: boolean[];
};

export type SpeakerIdentificationThresholdOptions = {
  /** Cosine similarity threshold in `[0, 1]`. Default `0.5`. */
  threshold?: number;
};

/** Options of `identify`: the threshold and a cancel. */
export type SpeakerIdentificationIdentifyOptions =
  SpeakerIdentificationThresholdOptions & {
    /**
     * Stops the call. It rejects with `name: 'AbortError'` and code
     * `SPEAKER_EMBEDDING_CANCELLED`. Native code stops while it waits for the
     * extractor, between one-second chunks of the audio and right after the
     * model run, which cannot itself be interrupted: a cancel that lands in
     * the run rejects when the run ends and its result is dropped.
     */
    signal?: AbortSignal;
  };

/** Shared by enroll / label / verify offline segment loops (progress). */
export type SpeakerIdentificationSegmentOptions =
  SpeakerIdentificationThresholdOptions & {
    /** Coarse start-of-step progress for multi-span enroll/label/verify loops. */
    onProgress?: (progress: OrchestrationProgress) => void;
    /**
     * Stops the call. Checked before the call and before each native step
     * (each span for label/verify, each speaker for enroll); a step that is
     * already running finishes first. On abort the promise rejects with
     * `code: 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`):
     * `labelOfflineSegments` releases its staging buffer and `segmentsOut`
     * stays empty; `enrollOfflineSegments` removes the speakers this call
     * already enrolled. A `labelOfflineSegments` call with a signal runs span
     * by span (no single native pass).
     */
    signal?: AbortSignal;
  };

/** Fired after a speech span is searched and staged during `labelOfflineSegments`. */
export type SpeakerIdentificationLabeledSegmentEvent = {
  segmentIndex: number;
  totalSegments: number;
  startSample: number;
  endSample: number;
  sampleRate: number;
  /** Length of the span, in µs. */
  durationUs: number;
  /** Matched enrolled name, or null when below threshold / unknown. */
  speakerName: string | null;
};

/** Options for `labelOfflineSegments` only. */
export type SpeakerIdentificationLabelOptions =
  SpeakerIdentificationSegmentOptions & {
    onLabeled?: (event: SpeakerIdentificationLabeledSegmentEvent) => void;
  };

/** Fired after a speech span is verified against an enrolled name. */
export type SpeakerIdentificationVerifiedSegmentEvent = {
  segmentIndex: number;
  totalSegments: number;
  startSample: number;
  endSample: number;
  sampleRate: number;
  /** Length of the span, in µs. */
  durationUs: number;
  /** Expected enrolled name for this span. */
  expectedName: string;
  matched: boolean;
};

/** Options for `verifyOfflineSegments` only. */
export type SpeakerIdentificationVerifyOptions =
  SpeakerIdentificationSegmentOptions & {
    onVerified?: (event: SpeakerIdentificationVerifiedSegmentEvent) => void;
  };

/**
 * Fired after each committed utterance is labeled during `labelLiveSegments`.
 * No `totalSegments` — the live stream is unbounded.
 */
export type SpeakerIdentificationLiveLabeledSegmentEvent = {
  segmentIndex: number;
  startSample: number;
  endSample: number;
  sampleRate: number;
  /** Length of the span, in µs. */
  durationUs: number;
  /** Matched enrolled name, or null when below threshold / unknown. */
  speakerName: string | null;
  confidence?: number;
};

/**
 * Options for `labelLiveSegments`.
 * `segmentation` is mandatory (live-overload contract); SID owns the speech policy.
 */
export type SpeakerIdentificationLiveLabelOptions =
  LiveOfflinePipelineBaseOptions &
    SpeakerIdentificationThresholdOptions & {
      onLabeled?: (event: SpeakerIdentificationLiveLabeledSegmentEvent) => void;
    };

/** One enrolled speaker in a {@link SpeakerEnrollmentBundle}. */
export type SpeakerEnrollmentEntry = {
  name: string;
  /**
   * Embedding row(s) for this speaker. Native export is one averaged
   * L2-normalized vector: `[averagedRow]`. Import still accepts N rows
   * (`manager.add` averages them).
   */
  embeddings: number[][];
};

/**
 * Versioned enrollment snapshot for cross-session persistence.
 * The SDK does not write files — apps store / load this object themselves.
 */
export type SpeakerEnrollmentBundle = {
  version: 1;
  dim: number;
  /**
   * Optional embedding-weights fingerprint from SID init (safer reload).
   * Prefer the engine cache-key JSON; import compares the weights path only
   * (provider / numThreads changes must not block gallery reload).
   */
  modelKey?: string;
  speakers: SpeakerEnrollmentEntry[];
};

export type ImportEnrollmentsOptions = {
  /**
   * When `true`, remove an existing speaker before re-adding.
   * Default `false` — name collision throws (same as `enroll`).
   */
  replaceExisting?: boolean;
};

export type ImportEnrollmentsResult = {
  imported: number;
  skipped: number;
};

export interface SpeakerIdentificationEngine {
  readonly instanceId: string;
  readonly managerId: string;
  readonly dim: number;
  /**
   * The provider of the attempt that created the engine, as a bare name (`'coreml'` for
   * `'coreml:<file>'`). See `ExecutionProvider`.
   */
  readonly executionProvider: ExecutionProvider;
  /**
   * Every attempt of the create call, in order (at least one); the last one created the
   * engine. See `ProviderRequest`.
   */
  readonly providerAttempts: readonly ProviderAttempt[];

  /**
   * Enroll a named speaker from one or more offline audio buffers.
   * Multiple clips are averaged (L2-normalized) by the native manager.
   * @throws {Error} `SPEAKER_EMBEDDING_COMPUTE_FAILED` — embedding extract failed.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_KIND_MISMATCH` — buffer is not offline audio.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native manager add failed.
   * @throws {Error} `SPEAKER_EMBEDDING_OUT_OF_MEMORY` — native ran out of memory.
   */
  enroll(
    name: string,
    audio: OfflineAudioBufferIdSource | OfflineAudioBufferIdSource[]
  ): Promise<void>;

  /**
   * Enroll from speech spans in an offline segment buffer.
   *
   * - `string`: all non-empty speech spans are extracted and averaged under that name.
   * - `string[]`: one name per speech span (`names.length` must equal the speech-span
   *   count after skipping silence/empty rows). Duplicate names in the list are
   *   grouped and averaged under that speaker (same multi-embedding `add` path).
   * @throws {Error} `SPEAKER_IDENTIFICATION_INVALID_ARGUMENT` — names, spans, or options are invalid.
   * @throws {Error} `SPEAKER_EMBEDDING_COMPUTE_FAILED` — embedding extract failed.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native manager add failed.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  enrollOfflineSegments(
    nameOrNames: string | string[],
    audioIn: OfflineAudioBufferIdSource,
    segmentsIn: OfflineSegmentBufferIdSource,
    options?: SpeakerIdentificationSegmentOptions
  ): Promise<void>;

  /**
   * Identify the closest enrolled speaker in offline audio.
   * @throws {Error} `SPEAKER_EMBEDDING_COMPUTE_FAILED` — embedding extract failed.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_KIND_MISMATCH` — buffer is not offline audio.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native search failed.
   * @throws {Error} `SPEAKER_EMBEDDING_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `SPEAKER_EMBEDDING_CANCELLED` — `options.signal` aborted; `name` is `'AbortError'`.
   */
  identify(
    audio: OfflineAudioBufferIdSource,
    options?: SpeakerIdentificationIdentifyOptions
  ): Promise<SpeakerIdentificationIdentifyResult>;

  /**
   * Search the enrollment gallery with a precomputed embedding (e.g. a
   * diarization cluster centroid from `getClusterEmbeddings()`).
   * Returns the best enrolled name above threshold, or `null`.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native search failed.
   */
  search(
    embedding: Float32Array,
    options?: SpeakerIdentificationThresholdOptions
  ): Promise<string | null>;

  /**
   * Identify each speech span and write a labeled copy into an empty
   * `segmentsOut` buffer (`payload.source: 'sid'`).
   * @throws {Error} `SPEAKER_IDENTIFICATION_INVALID_ARGUMENT` — buffers or label options are invalid.
   * @throws {Error} `SPEAKER_EMBEDDING_COMPUTE_FAILED` — embedding extract failed.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native search failed.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  labelOfflineSegments(
    audioIn: OfflineAudioBufferIdSource,
    segmentsIn: OfflineSegmentBufferIdSource,
    segmentsOut: OfflineSegmentBufferIdSource,
    options?: SpeakerIdentificationLabelOptions
  ): Promise<SpeakerIdentificationLabelResult>;

  /**
   * Live overload: attach speech segmentation to `audioIn`, label each committed
   * utterance into `segmentsOut`, and return a pipeline handle.
   * @throws {Error} `SPEAKER_IDENTIFICATION_INVALID_ARGUMENT` — live label options are invalid.
   * @throws {Error} `SPEAKER_IDENTIFICATION_INVALID_ARGUMENT` — live/offline overload mismatch or bad buffers.
   * @throws {Error} `SPEAKER_IDENTIFICATION_LABEL_FAILED` — live labeling pipeline failed.
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy, `attachedSegmentationEngineId` or `segmentLiveBufferId`.
   * @throws {Error} `SPEAKER_IDENTIFICATION_BUFFER_NOT_FOUND` — a live audio or segment buffer id is unknown or released.
   * @throws {Error} `SPEAKER_IDENTIFICATION_BUFFER_KIND_MISMATCH` — a buffer is not the required kind.
   * @throws {Error} `SPEAKER_IDENTIFICATION_BUFFER_NOT_RECORDING` — the live audio input or live segment output is not recording.
   * @throws {Error} `SPEAKER_IDENTIFICATION_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `SEGMENTATION_BUFFER_NOT_RECORDING` — with `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches.
   */
  labelLiveSegments(
    audioIn: LiveAudioBufferIdSource,
    segmentsOut: LiveSegmentBufferIdSource,
    options: SpeakerIdentificationLiveLabelOptions
  ): Promise<SpeakerIdentificationPipelineHandle>;

  /**
   * Verify that offline audio matches an enrolled name.
   * @throws {Error} `SPEAKER_EMBEDDING_COMPUTE_FAILED` — embedding extract failed.
   * @throws {Error} `SPEAKER_EMBEDDING_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native verify failed.
   * @throws {Error} `SPEAKER_EMBEDDING_OUT_OF_MEMORY` — native ran out of memory.
   */
  verify(
    name: string,
    audio: OfflineAudioBufferIdSource,
    options?: SpeakerIdentificationThresholdOptions
  ): Promise<boolean>;

  /**
   * Verify enrolled name(s) against each speech span (no segment Out buffer).
   *
   * - `string`: the same name is checked against every speech span.
   * - `string[]`: one expected name per speech span (`names.length` must equal
   *   the speech-span count after skipping silence/empty rows).
   *
   * Returns per-span match flags plus aggregate counts.
   * @throws {Error} `SPEAKER_IDENTIFICATION_INVALID_ARGUMENT` — names, spans, or options are invalid.
   * @throws {Error} `SPEAKER_EMBEDDING_COMPUTE_FAILED` — embedding extract failed.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native verify failed.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  verifyOfflineSegments(
    nameOrNames: string | string[],
    audioIn: OfflineAudioBufferIdSource,
    segmentsIn: OfflineSegmentBufferIdSource,
    options?: SpeakerIdentificationVerifyOptions
  ): Promise<SpeakerIdentificationVerifyResult>;

  /**
   * Remove an enrolled speaker.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native manager remove failed.
   */
  removeSpeaker(name: string): Promise<boolean>;
  /**
   * List enrolled speaker names.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native manager list failed.
   */
  listSpeakers(): Promise<string[]>;
  /**
   * Whether `name` is enrolled.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native manager lookup failed.
   */
  contains(name: string): Promise<boolean>;
  /**
   * Number of enrolled speakers.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native manager count failed.
   */
  numSpeakers(): Promise<number>;

  /**
   * Snapshot enrolled speakers from the native manager
   * (`listSpeakers` + `getEmbedding` per name). Each speaker is one averaged row.
   * @throws {Error} `SPEAKER_IDENTIFICATION_ENROLL_INVALID_RESULT` — a listed speaker has no readable embedding.
   */
  exportEnrollments(): Promise<SpeakerEnrollmentBundle>;

  /**
   * Restore speakers from a {@link SpeakerEnrollmentBundle} into this manager.
   * Does not write or read files — pass a previously exported (or app-built) bundle.
   * @throws {Error} `SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID` — bundle payload is malformed.
   * @throws {Error} `SPEAKER_IDENTIFICATION_ENROLLMENT_DIM_MISMATCH` — bundle dim does not match this engine.
   * @throws {Error} `SPEAKER_IDENTIFICATION_ENROLLMENT_MODEL_MISMATCH` — bundle model does not match this engine.
   * @throws {Error} `SPEAKER_EMBEDDING_MANAGER_FAILED` — native manager add failed.
   */
  importEnrollments(
    bundle: SpeakerEnrollmentBundle,
    options?: ImportEnrollmentsOptions
  ): Promise<ImportEnrollmentsResult>;

  destroy(): Promise<void>;
}

/** Error codes of speaker identification. */
export const SpeakerIdentificationErrorCode = {
  DESTROYED: 'SPEAKER_IDENTIFICATION_DESTROYED',
  ENROLLMENT_BUNDLE_INVALID: 'SPEAKER_IDENTIFICATION_ENROLLMENT_BUNDLE_INVALID',
  ENROLLMENT_DIM_MISMATCH: 'SPEAKER_IDENTIFICATION_ENROLLMENT_DIM_MISMATCH',
  ENROLLMENT_MODEL_MISMATCH: 'SPEAKER_IDENTIFICATION_ENROLLMENT_MODEL_MISMATCH',
  ENROLL_INVALID_RESULT: 'SPEAKER_IDENTIFICATION_ENROLL_INVALID_RESULT',
  INSTANCE_NOT_FOUND: 'SPEAKER_IDENTIFICATION_INSTANCE_NOT_FOUND',
  INVALID_ARGUMENT: 'SPEAKER_IDENTIFICATION_INVALID_ARGUMENT',
  LABEL_FAILED: 'SPEAKER_IDENTIFICATION_LABEL_FAILED',
  MANAGER_NOT_FOUND: 'SPEAKER_IDENTIFICATION_MANAGER_NOT_FOUND',
  OUT_OF_MEMORY: 'SPEAKER_IDENTIFICATION_OUT_OF_MEMORY',
  PIPELINE_ALREADY_RUNNING: 'SPEAKER_IDENTIFICATION_PIPELINE_ALREADY_RUNNING',
  BUFFER_NOT_FOUND: 'SPEAKER_IDENTIFICATION_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'SPEAKER_IDENTIFICATION_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'SPEAKER_IDENTIFICATION_BUFFER_NOT_RECORDING',
} as const;

export type SpeakerIdentificationErrorCode =
  | (typeof SpeakerIdentificationErrorCode)[keyof typeof SpeakerIdentificationErrorCode]
  | SpeakerEmbeddingErrorCode;
