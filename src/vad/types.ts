import type { FileSource } from '../fileio/types';
import type { StreamingPipelineErrorBuffer } from '../audiobuffer/streamingPipelineTypes';
import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import type {
  LiveSegmentBufferIdSource,
  OfflineSegmentBufferIdSource,
} from '../segmentbuffer/types';
import type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

export {
  DETECTION_SOURCES,
  isDetectionSource,
  type DetectionSource,
  type DetectedModelEntry,
  type ModelDetectResultBase,
  type VadDetectModelResult,
} from '../types/modelDetect';

export type VadConcreteModelType = 'silero_vad' | 'ten_vad';

export type VadModelType = VadConcreteModelType | 'auto';

export const VAD_MODEL_TYPES: readonly VadModelType[] = [
  'silero_vad',
  'ten_vad',
  'auto',
] as const;

export type VadPipelineStatus = {
  pipelineId: string;
  isRunning: boolean;
  isFlushing: boolean;
  queueDepth: number;
  chunksProcessed: number;
  unitsRead: number;
  unitsWritten: number;
  error: string | null;
  /** Module error code of `error` (for example `VAD_OUT_OF_MEMORY`), when the failure has one. */
  errorCode?: string | null;
  /** The execution provider of a `<MODULE>_PROVIDER_FAILED` failure; absent otherwise. */
  errorProvider?: string | null;
  /** The buffer `error` names (an output that went away), when it names one. */
  errorBuffer?: StreamingPipelineErrorBuffer | null;
};

export type VadSummary = {
  chunksProcessed: number;
  unitsRead: number;
  unitsWritten: number;
  segmentCount: number;
  /** Total detected speech, in µs. */
  speechDurationUs: number;
};

export type VadRuntimeTuningOptions = {
  /** Speech probability threshold (number ≥ 0; negative rejects with VAD_INVALID_ARGUMENT). Default: 0.5 */
  scoreThreshold?: number;
  /** Silence that ends a segment, in whole ms ≥ 0. Default: 250 */
  minSilenceDurationMs?: number;
  /** Speech needed to start a segment, in whole ms ≥ 0. Default: 250 */
  minSpeechDurationMs?: number;
  /** Longest segment before it is split, in whole ms ≥ 0. Default: 5000 */
  maxSpeechDurationMs?: number;
  /** Samples per detector window (whole number, below 1 = the default). Default: 512 for silero_vad, 256 for ten_vad */
  windowSize?: number;
};

export type SileroVadRuntimeOptions = {
  sileroVad: VadRuntimeTuningOptions;
  tenVad?: never;
};

export type TenVadRuntimeOptions = {
  tenVad: VadRuntimeTuningOptions;
  sileroVad?: never;
};

export type VadRuntimeOptions = SileroVadRuntimeOptions | TenVadRuntimeOptions;

/** Shared VAD init fields for auto and custom modes. */
export type VadInitializeOptionsShared = {
  /** Model sample rate in Hz (whole number). Default: 16000 */
  sampleRate?: number;
  runtimeOptions?: VadRuntimeOptions;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  /** Inference threads (whole number, below 1 = the default). Default: 1 */
  numThreads?: number;
  /** Native debug logging. Default: false */
  debug?: boolean;
};

/** Automatic model detection from a model directory (default). */
export type VadAutoInitializeOptions = VadInitializeOptionsShared & {
  initMode?: 'auto';
  modelSource: FileSource;
  quantization?: QuantizationPreference;
  modelType?: VadModelType;
};

/** Explicit model file path; skips native auto-detection. */
export type VadCustomInitializeOptions = VadInitializeOptionsShared & {
  initMode: 'custom';
  modelType: VadConcreteModelType;
  customConfig: import('./customConfig').VadCustomConfig;
};

/**
 * Configuration for VAD initialization. Discriminated by `initMode`:
 * auto mode scans a model directory; custom mode supplies an explicit {@link FileSource} for the ONNX file.
 */
export type VadInitializeOptions =
  | VadAutoInitializeOptions
  | VadCustomInitializeOptions;

export type VadLiveRunOptions = {
  /**
   * How many samples to drain from the live audio cursor per pump (streaming pipeline only).
   * Offline `createStreamingVad().process()` uses the model `windowSize` from runtime options, not this field.
   */
  chunkSize?: number;
  autoFlushOnInputEnded?: boolean;
  sourceTag?: string;
  /**
   * Minimum time between `onSpeechStateChanged` invocations on the returned pipeline handle.
   * `0` (default) = unthrottled.
   */
  speechStateEventMinIntervalMs?: number;
};

export type VadOfflineRunOptions = {
  sourceTag?: string;
  /**
   * When omitted or `mode: 'off'`, offline VAD runs a single native pass over the full buffer.
   * When `mode: 'auto'`, the segmentation engine splits offline audio into speech segments and
   * runs VAD per segment (see `src/vad/engine.ts` offline branch).
   */
  segmentation?: {
    mode?: 'off' | 'auto';
    policy?: SegmentationPolicy;
  };
  /**
   * Emitted only for **segmented** offline runs (`segmentation.mode: 'auto'` with at least one
   * speech segment). Not called for `mode: 'off'` (single native pass), matching offline STT
   * single-pass behaviour. Payload matches `OrchestrationProgress` in `pipeline/offlineOrchestrator.ts`.
   */
  onProgress?: (progress: OrchestrationProgress) => void;
  /**
   * Called for each speech segment as soon as it is written, in input order.
   * Only for **segmented** offline runs (`segmentation.mode: 'auto'`); with
   * `mode: 'off'` the single native pass writes all segments at once and this
   * is not called (read `segmentOut` after the call). Errors thrown by the
   * callback are ignored.
   */
  onSegment?: (segment: VadOfflineSegmentEvent) => void;
  /**
   * Stops the offline call. Checked before the call and before each segment
   * (`segmentation.mode: 'auto'`); a segment that is already running finishes
   * first. Currently, with `mode: 'off'`, only an abort before the start has
   * an effect.
   * On abort the promise rejects with `code: 'ORCHESTRATION_CANCELLED'`
   * (`name: 'AbortError'`) and the SDK releases its slice and staging
   * buffers. An offline `segmentOut` stays empty; a live `segmentOut` keeps
   * the segments appended before the abort.
   */
  signal?: AbortSignal;
};

/** One speech segment of an offline run, passed to `VadOfflineRunOptions.onSegment`. */
export type VadOfflineSegmentEvent = {
  /** 0-based position of the segment among the segments written so far. */
  segmentIndex: number;
  /** Segment range in the input audio, in samples. */
  startSample: number;
  endSample: number;
  sampleRate: number;
  /** Segment range in the input audio, in µs. */
  startUs: number;
  endUs: number;
  durationUs: number;
  confidence?: number;
};

export type VadRunOptions = VadLiveRunOptions | VadOfflineRunOptions;

/** Payload for {@link VadPipelineHandle.onSpeechStateChanged} (VAD live activity, not segment data). */
export type VadSpeechStateChangedEvent = {
  isSpeechDetected: boolean;
  pipelineId: string;
  ts?: number;
};

export type VadOfflineResult = {
  summary: VadSummary;
  segmentBufferId: string;
};

export type { OrchestrationProgress };

export type VadPipelineHandle = {
  instanceId: string;
  pipelineId: string;
  completed: Promise<VadSummary>;
  /**
   * Optional: react to VAD speech/activity without polling.
   * Throttle with `speechStateEventMinIntervalMs` in `VadLiveRunOptions` when starting the live pipeline.
   */
  onSpeechStateChanged?: (event: VadSpeechStateChangedEvent) => void;
  stop(): Promise<void>;
  flush(): Promise<void>;
  reset(): Promise<void>;
  getStatus(): Promise<VadPipelineStatus>;
};

export type VadLiveProcessInput = {
  audioIn: LiveAudioBufferIdSource;
  segmentOut: LiveSegmentBufferIdSource;
  options?: VadLiveRunOptions;
};

export type VadOfflineProcessInput = {
  audioIn: OfflineAudioBufferIdSource;
  segmentOut: OfflineSegmentBufferIdSource | LiveSegmentBufferIdSource;
  options?: VadOfflineRunOptions;
};

export interface VadEngine {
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
   * Run VAD on live or offline audio.
   * @throws {Error} `VAD_DESTROYED` — the engine was destroyed.
   * @throws {Error} `VAD_INVALID_ARGUMENT` — `onProgress` or `onSegment` is not a function.
   * @throws {Error} `VAD_BUFFER_NOT_FOUND` — audio or segment buffer is unknown.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `VAD_BUFFER_KIND_MISMATCH` — buffer is not the required kind.
   * @throws {Error} `VAD_BUFFER_NOT_RECORDING` — live path only: the live audio or segment buffer is already finalized.
   * @throws {Error} `VAD_PIPELINE_ALREADY_RUNNING` — a live pipeline of this engine is already running (live path), or it did not stop in time to be replaced.
   * @throws {Error} `VAD_SAMPLE_RATE_MISMATCH` — live path only: the input sample rate differs from the model rate.
   * @throws {Error} `VAD_INTERNAL_ERROR` — native VAD failed (offline run, or a live worker failure: `completed` rejects with it).
   * @throws {Error} `VAD_OUT_OF_MEMORY` — native ran out of memory (offline run, or a live pipeline that stops and rejects `completed` with it).
   * @throws {Error} `PIPELINE_FAILED` — `completed` fallback code, used only when native sends no code.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — offline `options.signal` aborted.
   */
  process(
    input: VadLiveProcessInput | VadOfflineProcessInput
  ): Promise<VadPipelineHandle | VadOfflineResult>;
  /**
   * Whether the last processed window contained speech.
   * @throws {Error} `VAD_INIT_FAILED` — the VAD model is not loaded.
   */
  isSpeechDetected(): Promise<boolean>;
  destroy(): Promise<void>;
}
