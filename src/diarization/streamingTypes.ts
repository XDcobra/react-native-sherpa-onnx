import type { FileSource } from '../fileio/types';
import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import type { LiveSegmentBufferIdSource } from '../segmentbuffer/types';
import type {
  StreamingPipelineCompletion,
  StreamingPipelineStatus,
} from '../audiobuffer/streamingPipelineTypes';
import type { DiarizationCustomConfig } from './customConfig';
import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

export type StreamingDiarizationConcreteModelType = 'sortformer';
export type StreamingDiarizationModelType =
  | StreamingDiarizationConcreteModelType
  | 'auto';

export const STREAMING_DIARIZATION_MODEL_TYPES: readonly StreamingDiarizationModelType[] =
  ['sortformer', 'auto'] as const;

export interface StreamingDiarizationInitializeOptionsShared {
  /** Inference threads (whole number, below 1 = the default). Default: 1 */
  numThreads?: number;
  /** to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  /** Native debug logging. Default: false */
  debug?: boolean;

  /** Onset probability threshold for hysteresis, in [0, 1]. Default: 0.5 */
  onset?: number;
  /** Offset probability threshold for hysteresis, in [0, 1]. Default: 0.5 */
  offset?: number;
  /** Padding added before each segment onset, in µs (whole number >= 0). Default: 0 */
  padOnsetUs?: number;
  /** Padding added after each segment offset, in µs (whole number >= 0). Default: 0 */
  padOffsetUs?: number;
  /** Minimum segment duration to keep, in ms. Default: 0 */
  minDurationOnMs?: number;
  /** Maximum gap between segments to merge, in ms. Default: 500 */
  minDurationOffMs?: number;
  /** Filter window size for the median filter across time, in model frames (whole number, below 1 = the default). Default: 11 */
  medianWindow?: number;

  /**
   * Number of model frames per processing chunk (e.g. 6 for low latency ~1.04s, 124 for default ~10.0s).
   * Each frame represents 80ms of audio.
   * Default: -1 (derived from the model metadata, 124).
   */
  chunkLen?: number;
  /**
   * Lookahead context frames appended after each chunk (e.g. 7 for low latency, 1 for default).
   * Each frame represents 80ms of audio.
   * Default: -1 (derived from the model metadata, 1).
   */
  rightContext?: number;
  /**
   * Maximum FIFO queue frames before frames are pushed to the speaker cache (e.g. 188, 124).
   * Default: -1 (derived from the model metadata, 124).
   */
  fifoLen?: number;
  /**
   * Named latency preset from pack `metadata.json` → `latency_presets`
   * (e.g. `offline`, `low_latency`, `very_low_latency`, `ultra_low_latency`).
   * Applies chunk/fifo/right_context from that preset; explicit `chunkLen` /
   * `rightContext` / `fifoLen` still win when set.
   */
  latencyPreset?: string;
}

export type StreamingDiarizationAutoInitializeOptions =
  StreamingDiarizationInitializeOptionsShared & {
    initMode?: 'auto';
    modelSource: FileSource;
    quantization?: QuantizationPreference;
    modelType?: StreamingDiarizationModelType;
  };

export type StreamingDiarizationCustomInitializeOptions =
  StreamingDiarizationInitializeOptionsShared & {
    initMode: 'custom';
    modelType: StreamingDiarizationConcreteModelType;
    customConfig: DiarizationCustomConfig;
  };

export type StreamingDiarizationInitializeOptions =
  | StreamingDiarizationAutoInitializeOptions
  | StreamingDiarizationCustomInitializeOptions;

export interface StreamingDiarizationOptions {
  /**
   * Number of samples to drain per read iteration (default 4096 = 256ms at 16kHz).
   */
  chunkSize?: number;
}

/** Options of {@link StreamingDiarizationEngine.feed} and `flush`. */
export interface StreamingDiarizationFeedOptions {
  /** Checked before the native call. */
  signal?: AbortSignal;
}

export interface DiarizationPipelineHandle {
  readonly instanceId: string;
  readonly pipelineId: string;
  readonly completed: Promise<StreamingPipelineCompletion>;
  stop(): Promise<void>;
  flush(): Promise<void>;
  reset(): Promise<void>;
  getStatus(): Promise<StreamingPipelineStatus>;
}

export interface StreamingDiarizationEngine {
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
  readonly sampleRate: number;
  readonly maxSpeakers: number;
  readonly feedSamples: number;
  readonly strideSamples: number;
  /** Algorithmic delay of the model on the signal, in µs. */
  readonly latencyUs: number;

  /**
   * Starts a zero-JS background worker draining audio directly from `audioIn`
   * and writing detected speaker segments into `segmentOut`.
   * @throws {Error} `DIARIZATION_FAILED` — native streaming pipeline failed.
   * @throws {Error} `DIARIZATION_BUFFER_NOT_FOUND` — live audio or segment buffer is unknown.
   * @throws {Error} `DIARIZATION_BUFFER_KIND_MISMATCH` — a buffer is not the required live kind.
   * @throws {Error} `DIARIZATION_BUFFER_NOT_RECORDING` — the live audio or segment buffer is already finalized.
   * @throws {Error} `DIARIZATION_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   * @throws {Error} `DIARIZATION_SAMPLE_RATE_MISMATCH` — the input sample rate differs from the model rate.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   */
  startPipeline(
    audioIn: LiveAudioBufferIdSource,
    segmentOut: LiveSegmentBufferIdSource,
    options?: StreamingDiarizationOptions
  ): Promise<DiarizationPipelineHandle>;

  /**
   * Feed a chunk of offline audio samples to the engine manually.
   * `options.signal` is checked before the native call; a feed that has
   * started runs to the end (it updates the engine state), so a loop over
   * chunks stops before the next chunk.
   * @throws {Error} `DIARIZATION_FAILED` — native feed failed.
   * @throws {Error} `DIARIZATION_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `DIARIZATION_DESTROYED` — the engine was destroyed.
   * @throws {Error} `DIARIZATION_INSTANCE_NOT_FOUND` — its native instance is gone.
   * @throws {Error} `ORCHESTRATION_CANCELLED` (`name: 'AbortError'`) — `options.signal` aborted before the call.
   */
  feed(
    audioIn: OfflineAudioBufferIdSource,
    options?: StreamingDiarizationFeedOptions
  ): Promise<Array<{ startUs: number; endUs: number; speaker: number }>>;

  /**
   * Flush remaining buffered audio, returning final detected segments.
   * `options.signal` is checked before the native call.
   * @throws {Error} `DIARIZATION_FAILED` — native flush failed.
   * @throws {Error} `DIARIZATION_DESTROYED` — the engine was destroyed.
   * @throws {Error} `DIARIZATION_INSTANCE_NOT_FOUND` — its native instance is gone.
   * @throws {Error} `ORCHESTRATION_CANCELLED` (`name: 'AbortError'`) — `options.signal` aborted before the call.
   */
  flush(
    options?: StreamingDiarizationFeedOptions
  ): Promise<Array<{ startUs: number; endUs: number; speaker: number }>>;

  /**
   * Reset internal streaming states (FIFO, speaker cache, silence tracking).
   * @throws {Error} `DIARIZATION_FAILED` — native reset failed.
   */
  reset(): Promise<void>;

  /**
   * Destroy the native engine and unload the model.
   * @throws {Error} `DIARIZATION_FAILED` — native destroy failed.
   */
  destroy(): Promise<void>;
}
