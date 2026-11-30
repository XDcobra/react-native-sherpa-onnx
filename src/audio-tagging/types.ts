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
import type { ExecutionProvider } from '../provider';

export type AudioTaggingConcreteModelType = 'ced' | 'zipformer';

export type AudioTaggingModelType = AudioTaggingConcreteModelType | 'auto';

export const AUDIO_TAGGING_MODEL_TYPES: readonly AudioTaggingModelType[] = [
  'ced',
  'zipformer',
  'auto',
] as const;

export const DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY: SegmentationPolicy = {
  evaluator: 'speech_energy_silence',
  silenceThresholdMs: 500,
  energyThresholdDb: -40,
  minSegmentMs: 1500,
  maxSegmentMs: 25000,
  hangoverMs: 300,
};

/**
 * Live OfflineLive workers skip spans shorter than this (Android/iOS).
 * Energy / continuous_frames policies must produce windows ≥ this floor.
 */
export const AUDIO_TAGGING_LIVE_MIN_SPAN_MS = 1500;

export const AudioTaggingErrorCode = {
  INVALID_ARGUMENT: 'AUDIO_TAGGING_INVALID_ARGUMENT',
  INIT_FAILED: 'AUDIO_TAGGING_INIT_FAILED',
  DESTROYED: 'AUDIO_TAGGING_DESTROYED',
  TAG_FAILED: 'AUDIO_TAGGING_TAG_FAILED',
  NOT_IMPLEMENTED: 'AUDIO_TAGGING_NOT_IMPLEMENTED',
  /**
   * A run failed under an execution provider other than cpu (Core ML, NNAPI,
   * XNNPACK, ...). `error.userInfo.provider` names it; re-create the engine
   * with `provider: 'cpu'` to continue.
   */
  PROVIDER_FAILED: 'AUDIO_TAGGING_PROVIDER_FAILED',
} as const;

export type AudioTaggingInitializeOptionsShared = {
  /** Default top-K applied when `tag()` omits `topK`. */
  topK?: number;
  numThreads?: number;
  /**
   * Execution provider (default `'cpu'`). Init steps per provider and iOS
   * version (Core ML: ML Program on iOS 17+, NeuralNetwork below): see
   * `ExecutionProvider` in `react-native-sherpa-onnx/provider`.
   */
  provider?: string;
  debug?: boolean;
};

export type AudioTaggingAutoInitializeOptions =
  AudioTaggingInitializeOptionsShared & {
    initMode?: 'auto';
    modelSource: FileSource;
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
   * The execution provider the engine was created with: the step of the init
   * fallback that won (the requested `provider`, or `'cpu'`). See
   * `ExecutionProvider`.
   */
  readonly executionProvider: ExecutionProvider;

  /**
   * Mode 1: Offline oneshot. Mode 2: Offline segmented when segmentation.mode=auto.
   * @throws {Error} `AUDIO_TAGGING_DESTROYED` — engine was destroyed.
   * @throws {Error} `AUDIO_TAGGING_INVALID_ARGUMENT` — audio or options are invalid.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — segmented auto policy fields are invalid.
   * @throws {Error} `AUDIO_TAGGING_TAG_FAILED` — native tag failed.
   * @throws {Error} `AUDIO_TAGGING_NOT_INITIALIZED` — engine is not initialized.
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
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy.
   */
  tag(
    audioIn: LiveAudioBufferIdSource,
    textOut: LiveTextBufferIdSource,
    options: AudioTaggingLivePipelineOptions
  ): Promise<AudioTaggingPipelineHandle>;

  destroy(): Promise<void>;
}
