import type { FileSource } from '../fileio/types';
import type { QuantizationPreference } from '../download/types';
import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import type { LiveOfflinePipelineBaseOptions } from '../livePipeline';
import type {
  LiveSegmentBufferIdSource,
  OfflineSegmentBufferIdSource,
} from '../segmentbuffer/types';
import type { SegmentationPolicy } from '../segment/engine-types';
import type {
  ErrorRecoveryStrategy,
  OrchestrationProgress,
} from '../pipeline/offlineOrchestrator';
import type { LiveTextBufferIdSource } from '../textbuffer/types';
import type { AudioTaggingCustomConfig } from './customConfig';
import type { AudioTaggingPipelineHandle } from './streamingTypes';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';
import { DEFAULT_SHORT_SPEECH_SEGMENTATION_POLICY } from '../segment/defaultPolicies';

export type AudioTaggingConcreteModelType = 'ced' | 'zipformer';

export type AudioTaggingModelType = AudioTaggingConcreteModelType | 'auto';

export const AUDIO_TAGGING_MODEL_TYPES: readonly AudioTaggingModelType[] = [
  'ced',
  'zipformer',
  'auto',
] as const;

export const DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY: SegmentationPolicy =
  DEFAULT_SHORT_SPEECH_SEGMENTATION_POLICY;

/**
 * Live OfflineLive workers skip spans shorter than this (Android/iOS).
 * Energy / continuous_frames policies must produce windows ≥ this floor.
 */
export const AUDIO_TAGGING_LIVE_MIN_SPAN_MS = 1500;

export const AudioTaggingErrorCode = {
  /** A blank instance id, an init option that is not usable, or a malformed input. */
  INVALID_ARGUMENT: 'AUDIO_TAGGING_INVALID_ARGUMENT',
  /**
   * No usable engine for the instance id: never initialized, destroyed, or its re-init failed
   * (the id stays registered without an engine until an init succeeds or it is destroyed).
   */
  INSTANCE_NOT_FOUND: 'AUDIO_TAGGING_INSTANCE_NOT_FOUND',
  /**
   * An init of the same instance id already runs, or a running use of its engine did not end
   * within the wait of a re-init: nothing was released or loaded, the engine is still usable. A
   * destroy is never busy.
   */
  INSTANCE_BUSY: 'AUDIO_TAGGING_INSTANCE_BUSY',
  INIT_FAILED: 'AUDIO_TAGGING_INIT_FAILED',
  DESTROYED: 'AUDIO_TAGGING_DESTROYED',
  TAG_FAILED: 'AUDIO_TAGGING_TAG_FAILED',
  BUFFER_NOT_FOUND: 'AUDIO_TAGGING_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'AUDIO_TAGGING_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'AUDIO_TAGGING_BUFFER_NOT_RECORDING',
  /**
   * A pipeline start found a running pipeline of this engine that did not stop within the
   * replace wait (it keeps the engine).
   */
  PIPELINE_ALREADY_RUNNING: 'AUDIO_TAGGING_PIPELINE_ALREADY_RUNNING',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'AUDIO_TAGGING_PROVIDER_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'AUDIO_TAGGING_OUT_OF_MEMORY',
  BUFFER_EMPTY: 'AUDIO_TAGGING_BUFFER_EMPTY',
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  DESTROY_FAILED: 'AUDIO_TAGGING_DESTROY_FAILED',
  DETECT_FAILED: 'AUDIO_TAGGING_DETECT_FAILED',
  FAILED: 'AUDIO_TAGGING_FAILED',
} as const;

export type AudioTaggingErrorCode =
  (typeof AudioTaggingErrorCode)[keyof typeof AudioTaggingErrorCode];

export type AudioTaggingInitializeOptionsShared = {
  /** Default top-K applied when `tag()` omits `topK` (whole number, below 1 = the default). Default: 5 */
  topK?: number;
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

export type AudioTaggingAutoInitializeOptions =
  AudioTaggingInitializeOptionsShared & {
    initMode?: 'auto';
    modelSource: FileSource;
    /** Quantization preference, honoured by the native model detection. Defaults to 'auto'. */
    quantization?: QuantizationPreference;
    modelType?: AudioTaggingModelType;
  };

export type AudioTaggingCustomInitializeOptions =
  AudioTaggingInitializeOptionsShared & {
    initMode: 'custom';
    modelType: AudioTaggingConcreteModelType;
    customConfig: AudioTaggingCustomConfig;
  };

export type AudioTaggingInitializeOptions =
  | AudioTaggingAutoInitializeOptions
  | AudioTaggingCustomInitializeOptions;

export type AudioTaggingTagOptions = {
  topK?: number;
  segmentation?: {
    mode?: 'off' | 'manual' | 'auto';
    policy?: SegmentationPolicy;
  };
  errorRecovery?: ErrorRecoveryStrategy;
  /**
   * Called at the start of each segment (segmented runs only). Audio position
   * of the segment: `currentSegmentStartUs` / `currentSegmentEndUs`.
   */
  onProgress?: (progress: OrchestrationProgress) => void;
  /** Called as each segment is tagged (segmented runs only). */
  onSegment?: (event: AudioTaggingSegmentEvent) => void;
  /** Optional OfflineSegmentBuffer to populate with AudioTaggingSpeechSegmentPayload. */
  targetSegmentBuffer?: OfflineSegmentBufferIdSource;
  /**
   * Stops the call. Checked before the call and before each segment; a segment
   * that is already running finishes first. On abort the promise rejects with
   * `code: 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`), temporary
   * segment buffers are released and `targetSegmentBuffer` stays empty.
   */
  signal?: AbortSignal;
};

export type AudioTaggingEvent = {
  name: string;
  index: number;
  prob: number;
};

export type AudioTaggingResult = {
  events: AudioTaggingEvent[];
  /** Highest-probability event, when any events were returned. */
  primary?: AudioTaggingEvent;
  /** Length of the tagged audio, in µs. */
  audioDurationUs: number;
  /** For one-shot offline runs, native inference time only, in milliseconds. */
  elapsedMs: number;
  topK: number;
};

/** One tagged segment of a segmented offline `tag()` run. */
export type AudioTaggingSegmentEvent = {
  /** 0-based position of the segment in this run. */
  segmentIndex: number;
  segmentCount: number;
  /** Position in the input audio, in µs. */
  startUs: number;
  endUs: number;
  durationUs: number;
  result: AudioTaggingResult;
};

export type SegmentedAudioTaggingResult = {
  segments: AudioTaggingSegmentEvent[];
  totalSegments: number;
  processingTimeMs: number;
};

/** Live `onSegment` event mapped from LiveText commits. */
export type AudioTaggingLiveSegmentEvent = {
  segmentIndex: number;
  /** Position in the live audio, in µs. */
  startUs: number;
  endUs: number;
  durationUs: number;
  result: AudioTaggingResult;
};

/**
 * Options for Mode 3 live overload:
 * `tag(liveAudio, liveText, options)`.
 */
export interface AudioTaggingLivePipelineOptions
  extends LiveOfflinePipelineBaseOptions {
  topK?: number;
  onSegment?: (event: AudioTaggingLiveSegmentEvent) => void;
  /** Optional live segment buffer to annotate with AudioTaggingSpeechSegmentPayload. */
  targetSegmentBuffer?: LiveSegmentBufferIdSource;
}

export interface AudioTaggingEngine {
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
   * Mode 1: Offline oneshot. Mode 2: Offline segmented when segmentation.mode=auto.
   * @throws {Error} `AUDIO_TAGGING_DESTROYED` — engine was destroyed.
   * @throws {Error} `AUDIO_TAGGING_INVALID_ARGUMENT` — audio or options are invalid.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — segmented auto policy fields are invalid.
   * @throws {Error} `AUDIO_TAGGING_TAG_FAILED` — native tag failed.
   * @throws {Error} `AUDIO_TAGGING_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
   * @throws {Error} `AUDIO_TAGGING_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `AUDIO_TAGGING_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `AUDIO_TAGGING_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  tag(
    offlineAudio: OfflineAudioBufferIdSource,
    options?: AudioTaggingTagOptions
  ): Promise<AudioTaggingResult | SegmentedAudioTaggingResult>;

  /**
   * Mode 3: Live overload — mandatory segmentation; commits primary event name
   * (+ meta top-K) into LiveText; optional live targetSegmentBuffer.
   * @throws {Error} `AUDIO_TAGGING_DESTROYED` — engine was destroyed.
   * @throws {Error} `AUDIO_TAGGING_INVALID_ARGUMENT` — live/offline overload mismatch or bad buffers.
   * @throws {Error} `AUDIO_TAGGING_TAG_FAILED` — live tag pipeline failed.
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy, `attachedSegmentationEngineId` or `segmentLiveBufferId`.
   * @throws {Error} `AUDIO_TAGGING_BUFFER_NOT_FOUND` — a live audio, text or segment buffer id is unknown or released.
   * @throws {Error} `AUDIO_TAGGING_BUFFER_KIND_MISMATCH` — a buffer is not the required kind.
   * @throws {Error} `AUDIO_TAGGING_BUFFER_NOT_RECORDING` — the live audio input, live text output or target segment output is not recording.
   * @throws {Error} `AUDIO_TAGGING_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `SEGMENTATION_BUFFER_NOT_RECORDING` — with `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches.
   */
  tag(
    audioIn: LiveAudioBufferIdSource,
    textOut: LiveTextBufferIdSource,
    options: AudioTaggingLivePipelineOptions
  ): Promise<AudioTaggingPipelineHandle>;

  destroy(): Promise<void>;
}
