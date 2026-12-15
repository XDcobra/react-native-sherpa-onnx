import type { FileSource } from '../fileio/types';
import type {
  OfflineTextBufferIdSource,
  OfflineTextBufferRef,
  LiveTextBufferIdSource,
} from '../textbuffer/types';
import type {
  OrchestrationProgress,
  ErrorRecoveryStrategy,
  RetryExhaustedFallback,
} from '../pipeline/offlineOrchestrator';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { SegmentLinkMapRef } from '../segment/segment-link';
import type { TextSegment } from '../segment/segment';
import type { LiveOfflinePipelineBaseOptions } from '../livePipeline';
import type { PunctuationPipelineHandle } from './streamingTypes';
import type { TextInputNormalization } from './textInputNormalization';
import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

/** v1: only `processingTimeMs` (native punctuate duration in milliseconds). */
export type PunctuateResult = {
  processingTimeMs: number;
  status?: 'complete' | 'partial' | 'failed';
  totalSegments?: number;
  completedSegments?: number;
  skippedSegments?: Array<{
    segmentIndex: number;
    segmentId: string;
    error: string;
    /** Native error code (e.g. `PUNCTUATION_OUT_OF_MEMORY`) when the error carried one. */
    code?: string;
    retryCount: number;
  }>;
  failedSegment?: {
    segmentIndex: number;
    segmentId: string;
    error: string;
    /** Native error code (e.g. `PUNCTUATION_OUT_OF_MEMORY`) when the error carried one. */
    code?: string;
    retryCount: number;
  };
};

export type PunctuationSegmentationMode = 'off' | 'manual' | 'auto';

export type PunctuateOptions = {
  /**
   * Input casing before inference. Default: `'none'`: offline CT-Transformer looks tokens up in
   * lowercase itself and keeps the input casing in its output.
   */
  textInputNormalization?: TextInputNormalization;
  segmentation?: {
    mode?: PunctuationSegmentationMode;
    policy?: SegmentationPolicy;
  };
  errorRecovery?: ErrorRecoveryStrategy;
  maxRetriesPerSegment?: number;
  retryExhaustedFallback?: RetryExhaustedFallback;
  onProgress?: (progress: OrchestrationProgress) => void;
  overlapChars?: number;
  textSkipPlaceholder?: string;
  linkMap?: SegmentLinkMapRef;
  /**
   * Stops the call. Checked before the call and before each segment and retry; a segment that is already running
   * finishes first. On abort the promise rejects with `code:
   * 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`) and `textOut` stays empty.
   */
  signal?: AbortSignal;
};

export type PunctuationModelType = 'ct_transformer' | 'auto';

export type PunctuationConcreteModelType = 'ct_transformer';

export const PUNCTUATION_MODEL_TYPES: readonly PunctuationModelType[] = [
  'ct_transformer',
  'auto',
] as const;

export type PunctuationInitializeOptionsShared = {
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
};

export type PunctuationAutoInitializeOptions =
  PunctuationInitializeOptionsShared & {
    initMode?: 'auto';
    /** Directory-backed model source used for punctuation initialization. */
    modelSource: FileSource;
    quantization?: QuantizationPreference;
    /**
     * `'auto'` resolves **offline CT only** (same as `ct_transformer` for native detect).
     * Does not select online/CNN layout.
     */
    modelType?: PunctuationModelType;
  };

export type PunctuationCustomInitializeOptions =
  PunctuationInitializeOptionsShared & {
    initMode: 'custom';
    modelType: PunctuationConcreteModelType;
    customConfig: import('./customConfig').PunctuationCustomConfig;
  };

export type PunctuationInitializeOptions =
  | PunctuationAutoInitializeOptions
  | PunctuationCustomInitializeOptions;

export type PunctuationEngine = {
  readonly instanceId: string;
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
   * Batch punctuation on offline text buffers.
   * Reads from an `OfflineTextBuffer` and writes punctuated text into an
   * offline output buffer.
   * @throws {Error} `PUNCTUATION_INTERNAL_ERROR` — segmented output was not an offline text buffer.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — segmentation policy fields are invalid.
   * @throws {Error} `PUNCTUATION_FAILED` — native punctuate failed.
   * @throws {Error} `PUNCTUATION_OUT_OF_MEMORY` — the run ran out of memory.
   * @throws {Error} `PUNCTUATION_PROVIDER_FAILED` — the run failed on a provider other than cpu (`error.userInfo.provider`).
   * @throws {Error} `PUNCTUATION_INSTANCE_NOT_FOUND` — engine was destroyed.
   * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — text buffers or options are invalid.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted before the call, a segment or a retry started (`name: 'AbortError'`).
   */
  punctuate(
    textIn: OfflineTextBufferIdSource,
    textOut: OfflineTextBufferIdSource,
    options?: PunctuateOptions
  ): Promise<PunctuateResult>;

  /**
   * Live overload on the offline CT punctuation engine.
   * Consumes committed text segments from a `LiveTextBuffer` and writes
   * punctuated committed segments to a live output buffer.
   * Segmentation policy is mandatory for this path.
   * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — live/offline overload mismatch.
   * @throws {Error} `PUNCTUATION_FAILED` — native pipeline failed.
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy, `attachedSegmentationEngineId` or `segmentLiveBufferId`.
   * @throws {Error} `PUNCTUATION_BUFFER_NOT_FOUND` — a live text or segment buffer id is unknown or released.
   * @throws {Error} `PUNCTUATION_BUFFER_KIND_MISMATCH` — a buffer is not the required kind.
   * @throws {Error} `PUNCTUATION_BUFFER_NOT_RECORDING` — the live text input or output is not recording.
   * @throws {Error} `PUNCTUATION_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   * @throws {Error} `SEGMENTATION_BUFFER_NOT_RECORDING` — with `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches.
   */
  punctuate(
    textIn: LiveTextBufferIdSource,
    textOut: LiveTextBufferIdSource,
    options: PunctuationLivePipelineOptions
  ): Promise<PunctuationPipelineHandle>;

  /**
   * Punctuate a plain string into caller-owned `textOut`.
   * @throws {Error} `PUNCTUATION_INTERNAL_ERROR` — segmented output was not an offline text buffer.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — segmentation policy fields are invalid.
   * @throws {Error} `PUNCTUATION_FAILED` — native punctuate failed.
   * @throws {Error} `PUNCTUATION_OUT_OF_MEMORY` — the run ran out of memory.
   * @throws {Error} `PUNCTUATION_PROVIDER_FAILED` — the run failed on a provider other than cpu (`error.userInfo.provider`).
   * @throws {Error} `PUNCTUATION_INSTANCE_NOT_FOUND` — engine was destroyed.
   * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — `textOut` or options are invalid.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted before the call, a segment or a retry started (`name: 'AbortError'`).
   */
  punctuateString(
    plain: string,
    textOut: OfflineTextBufferRef,
    options?: PunctuateOptions
  ): Promise<PunctuateResult>;
  destroy(): Promise<void>;
};

export interface PunctuationLivePipelineOptions
  extends LiveOfflinePipelineBaseOptions {
  /**
   * Input casing before inference. Default: `'none'`: offline CT-Transformer looks tokens up in
   * lowercase itself and keeps the input casing in its output.
   */
  textInputNormalization?: TextInputNormalization;
  /**
   * Optional mirror callback for each committed punctuated output segment.
   * Commit-only path: no partial callback is exposed.
   */
  onSegment?: (segment: TextSegment) => void;
}
