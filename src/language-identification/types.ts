import type { FileSource } from '../fileio/types';
import type { QuantizationPreference } from '../download/types';
import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import type {
  LiveSegmentBufferIdSource,
  OfflineSegmentBufferIdSource,
} from '../segmentbuffer/types';
import type { LiveTextBufferIdSource } from '../textbuffer/types';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { LiveOfflinePipelineBaseOptions } from '../livePipeline';
import type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';
import type { LanguageIdCustomConfig } from './customConfig';
import type { LanguageIdPipelineHandle } from './streamingTypes';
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
  type LanguageIdDetectModelResult,
  type ModelDetectResultBase,
} from '../types/modelDetect';

export type { OrchestrationProgress };

export type LanguageIdConcreteModelType = 'whisper';

export type LanguageIdModelType = LanguageIdConcreteModelType | 'auto';

export const LANGUAGE_ID_MODEL_TYPES: readonly LanguageIdModelType[] = [
  'whisper',
  'auto',
] as const;

export type LanguageIdDetectOptions = {
  modelType?: LanguageIdModelType;
  assetName?: string;
  quantization?: QuantizationPreference;
};

export const DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY: SegmentationPolicy = {
  evaluator: 'speech_energy_silence',
  silenceThresholdMs: 500,
  energyThresholdDb: -40,
  minSegmentMs: 1500,
  maxSegmentMs: 25000,
  hangoverMs: 300,
};

export const LanguageIdErrorCode = {
  /** A blank instance id, an init option that is not usable, or a malformed input. */
  INVALID_ARGUMENT: 'LANGUAGE_ID_INVALID_ARGUMENT',
  /**
   * No usable engine for the instance id: never initialized, destroyed, or its re-init failed
   * (the id stays registered without an engine until an init succeeds or it is destroyed).
   */
  INSTANCE_NOT_FOUND: 'LANGUAGE_ID_INSTANCE_NOT_FOUND',
  /**
   * An init of the same instance id already runs, or a running use of its engine did not end
   * within the wait of a re-init: nothing was released or loaded, the engine is still usable. A
   * destroy is never busy.
   */
  INSTANCE_BUSY: 'LANGUAGE_ID_INSTANCE_BUSY',
  BUFFER_NOT_FOUND: 'LANGUAGE_ID_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'LANGUAGE_ID_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'LANGUAGE_ID_BUFFER_NOT_RECORDING',
  /**
   * A pipeline start found a running pipeline of this engine that did not stop within the
   * replace wait (it keeps the engine).
   */
  PIPELINE_ALREADY_RUNNING: 'LANGUAGE_ID_PIPELINE_ALREADY_RUNNING',
  BUFFER_EMPTY: 'LANGUAGE_ID_AUDIO_BUFFER_EMPTY',
  INIT_FAILED: 'LANGUAGE_ID_INIT_FAILED',
  IDENTIFY_FAILED: 'LANGUAGE_ID_IDENTIFY_FAILED',
  DESTROYED: 'LANGUAGE_ID_DESTROYED',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'LANGUAGE_ID_PROVIDER_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'LANGUAGE_ID_OUT_OF_MEMORY',
  DESTROY_FAILED: 'LANGUAGE_ID_DESTROY_FAILED',
  DETECT_FAILED: 'LANGUAGE_ID_DETECT_FAILED',
  FAILED: 'LANGUAGE_ID_FAILED',
} as const;

export type LanguageIdErrorCode =
  (typeof LanguageIdErrorCode)[keyof typeof LanguageIdErrorCode];

export interface LanguageIdInitializeOptions {
  /** Model directory or archive FileSource (Whisper multilingual model). */
  modelSource?: FileSource;
  /** Explicit custom model paths for encoder and decoder. */
  customConfig?: LanguageIdCustomConfig;
  /** Quantization preference ('auto' | 'int8' | 'fp16' | 'fp32'), honoured by the native model detection. Defaults to 'auto'. */
  quantization?: QuantizationPreference;
  /** Inference threads (whole number, below 1 = the default). Default: 1 */
  numThreads?: number;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  /** Number of tail padding frames for Whisper (whole number, below -1 = the default). Default: -1 (the engine's own default) */
  tailPaddings?: number;
  /** Enable verbose native logging. Default: false */
  debug?: boolean;
}

/** Result for single-chunk / oneshot offline evaluation (<= 30s). */
export interface LanguageIdResult {
  /** Predicted ISO 639 language code, e.g. 'en', 'de', 'fr', 'zh'. */
  lang: string;
  /** Length of the evaluated audio, in µs. */
  audioDurationUs: number;
  /** Inference processing duration in milliseconds. */
  elapsedMs: number;
}

/** A single language switch event along a speech timeline. */
export interface LanguageSwitchEntry {
  /** Where the new language began in the input audio, in µs. */
  atUs: number;
  /** Previous language code (or null if first segment). */
  from: string | null;
  /** New language code. */
  to: string;
  /** Index of the segment where the transition occurred. */
  segmentIndex: number;
}

/** One detected speech segment with language information. */
export interface LanguageIdSegmentEntry {
  segmentIndex: number;
  /** Position in the input audio, in µs. */
  startUs: number;
  endUs: number;
  durationUs: number;
  lang: string;
}

/** Event fired whenever speech transitions from one language to another. */
export interface LanguageChangedEvent {
  previousLang: string | null;
  currentLang: string;
  /** Where the new language began, in µs. */
  atUs: number;
  segmentIndex: number;
}

/** Event fired after each speech segment is evaluated. */
export interface LanguageIdSegmentEvent {
  segmentIndex: number;
  totalSegments?: number;
  /** Position in the input audio, in µs. */
  startUs: number;
  endUs: number;
  durationUs: number;
  lang: string;
}

/** Detailed result for long-form offline audio with code-switching analysis. */
export interface SegmentedLanguageIdResult {
  /** Dominant language across all speech (duration-weighted). */
  dominantLanguage: string;
  /** Duration-weighted distribution of languages (fractions summing to 1.0, e.g. { en: 0.65, de: 0.35 }). */
  distribution: Record<string, number>;
  /** Chronological list of language switches detected across the audio. */
  switches: LanguageSwitchEntry[];
  /** Detailed segment-by-segment language timeline. */
  segments: LanguageIdSegmentEntry[];
  totalSegments: number;
  processingTimeMs: number;
}

export interface LanguageIdOptions {
  /** Segmentation policy for long-form audio. If omitted or 'off', runs oneshot (<= 30s). */
  segmentation?: {
    mode?: 'off' | 'auto';
    policy?: SegmentationPolicy;
  };
  /** Progress callback during multi-segment processing. */
  onProgress?: (progress: OrchestrationProgress) => void;
  /** Fired for every evaluated speech segment. */
  onSegment?: (event: LanguageIdSegmentEvent) => void;
  /** Fired specifically when a language switch is detected between segments. */
  onLanguageChanged?: (event: LanguageChangedEvent) => void;
  /** Optional target OfflineSegmentBuffer to populate with LanguageIdSpeechSegmentPayload. */
  targetSegmentBuffer?: OfflineSegmentBufferIdSource;
  /**
   * Stops the call. Checked before the call and before each segment; a segment
   * that is already running finishes first. On abort the promise rejects with
   * `code: 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`), temporary
   * segment buffers are released and `targetSegmentBuffer` stays empty.
   * A segmented call with a signal runs span by span (no single native pass).
   */
  signal?: AbortSignal;
}

/** Options for `labelOfflineSegments`. */
export interface LanguageIdLabelOptions {
  onProgress?: (progress: OrchestrationProgress) => void;
  /** Fired for every evaluated speech segment. */
  onSegment?: (event: LanguageIdSegmentEvent) => void;
  /** Fired specifically when a language switch is detected between segments. */
  onLanguageChanged?: (event: LanguageChangedEvent) => void;
  /**
   * Stops the call. Checked before the call and before each segment; a segment
   * that is already running finishes first. On abort the promise rejects with
   * `code: 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`), the staging
   * buffer is released and `segmentsOut` stays empty. A call with a signal
   * runs span by span (no single native pass).
   */
  signal?: AbortSignal;
}

/**
 * Options for Mode 3 live overload:
 * `identify(liveAudio, liveText, options)`.
 */
export interface LanguageIdLivePipelineOptions
  extends LiveOfflinePipelineBaseOptions {
  /** Fired for every evaluated speech segment. */
  onSegment?: (event: LanguageIdSegmentEvent) => void;
  /** Fired when the spoken language switches between segments. */
  onLanguageChanged?: (event: LanguageChangedEvent) => void;
  /** Optional live segment buffer to annotate with LanguageIdSpeechSegmentPayload. */
  targetSegmentBuffer?: LiveSegmentBufferIdSource;
}

/** Result from `labelOfflineSegments`. */
export interface LanguageIdLabelResult {
  labeledCount: number;
  dominantLanguage: string;
  distribution: Record<string, number>;
  switches: LanguageSwitchEntry[];
}

export interface LanguageIdEngine {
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
   * Mode 1: Offline Oneshot (<= 30s)
   * Evaluates audio buffer directly in a single pass.
   * @throws {Error} `LANGUAGE_ID_DESTROYED` — engine was destroyed.
   * @throws {Error} `LANGUAGE_ID_INVALID_ARGUMENT` — audio or options are invalid.
   * @throws {Error} `LANGUAGE_ID_IDENTIFY_FAILED` — native identify failed.
   * @throws {Error} `LANGUAGE_ID_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
   * @throws {Error} `LANGUAGE_ID_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `LANGUAGE_ID_AUDIO_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `LANGUAGE_ID_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  identify(
    audio: OfflineAudioBufferIdSource,
    options?: LanguageIdOptions & {
      segmentation?: { mode?: 'off' };
    }
  ): Promise<LanguageIdResult>;

  /**
   * Mode 2: Offline Segmented (Long-form Audio & Code-Switching)
   * Slices long audio via segmentation policy, evaluates each speech span,
   * compiles code-switching timeline and duration-weighted distribution.
   * @throws {Error} `LANGUAGE_ID_DESTROYED` — engine was destroyed.
   * @throws {Error} `LANGUAGE_ID_INVALID_ARGUMENT` — audio or options are invalid.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — segmentation policy fields are invalid.
   * @throws {Error} `LANGUAGE_ID_IDENTIFY_FAILED` — native identify failed.
   * @throws {Error} `LANGUAGE_ID_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `LANGUAGE_ID_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  identify(
    audio: OfflineAudioBufferIdSource,
    options: LanguageIdOptions & {
      segmentation: { mode: 'auto'; policy?: SegmentationPolicy };
    }
  ): Promise<SegmentedLanguageIdResult>;

  /**
   * Mode 3: Live Overload (Real-time Streaming)
   * Connects LiveAudioBuffer to LiveTextBuffer via segmentation engine worker,
   * commits detected language tags to text buffer, and emits onSegment/onLanguageChanged.
   * @throws {Error} `LANGUAGE_ID_DESTROYED` — engine was destroyed.
   * @throws {Error} `LANGUAGE_ID_INVALID_ARGUMENT` — live/offline overload mismatch or bad buffers.
   * @throws {Error} `LANGUAGE_ID_IDENTIFY_FAILED` — live identify pipeline failed.
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy, `attachedSegmentationEngineId` or `segmentLiveBufferId`.
   * @throws {Error} `LANGUAGE_ID_BUFFER_NOT_FOUND` — a live audio, text or segment buffer id is unknown or released.
   * @throws {Error} `LANGUAGE_ID_BUFFER_KIND_MISMATCH` — a buffer is not the required kind.
   * @throws {Error} `LANGUAGE_ID_BUFFER_NOT_RECORDING` — the live audio input, live text output or target segment output is not recording.
   * @throws {Error} `LANGUAGE_ID_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `SEGMENTATION_BUFFER_NOT_RECORDING` — with `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches.
   */
  identify(
    audioIn: LiveAudioBufferIdSource,
    textOut: LiveTextBufferIdSource,
    options: LanguageIdLivePipelineOptions
  ): Promise<LanguageIdPipelineHandle>;

  /**
   * General signature for identify (offline).
   * @throws {Error} `LANGUAGE_ID_DESTROYED` — engine was destroyed.
   * @throws {Error} `LANGUAGE_ID_INVALID_ARGUMENT` — audio or options are invalid.
   * @throws {Error} `LANGUAGE_ID_IDENTIFY_FAILED` — native identify failed.
   * @throws {Error} `LANGUAGE_ID_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
   * @throws {Error} `LANGUAGE_ID_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `LANGUAGE_ID_AUDIO_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — segmented auto policy fields are invalid.
   * @throws {Error} `LANGUAGE_ID_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  identify(
    audio: OfflineAudioBufferIdSource,
    options?: LanguageIdOptions
  ): Promise<LanguageIdResult | SegmentedLanguageIdResult>;

  /**
   * Label existing speech segments in an OfflineSegmentBuffer with LanguageIdSpeechSegmentPayload.
   * @throws {Error} `LANGUAGE_ID_DESTROYED` — engine was destroyed.
   * @throws {Error} `LANGUAGE_ID_INVALID_ARGUMENT` — buffers or options are invalid.
   * @throws {Error} `LANGUAGE_ID_IDENTIFY_FAILED` — native identify failed.
   * @throws {Error} `LANGUAGE_ID_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `LANGUAGE_ID_AUDIO_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `LANGUAGE_ID_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  labelOfflineSegments(
    audioIn: OfflineAudioBufferIdSource,
    segmentsIn: OfflineSegmentBufferIdSource,
    segmentsOut: OfflineSegmentBufferIdSource,
    options?: LanguageIdLabelOptions
  ): Promise<LanguageIdLabelResult>;

  /** Release native resources. */
  destroy(): Promise<void>;
}
