import type { FileSource } from '../fileio/types';
import type { QuantizationPreference } from '../download/types';
import type {
  OfflineAudioBufferIdSource,
  LiveAudioBufferIdSource,
} from '../audiobuffer/types';
import type { SpeechSegment } from '../segment/segment';
import type { LiveOfflinePipelineBaseOptions } from '../livePipeline';
import type { EnhancementPipelineHandle } from './streamingTypes';
import type {
  AudioPreserveTimingOptions,
  AudioToAudioTimelineSegment,
  ErrorRecoveryStrategy,
  FailedSegmentInfo,
  OrchestrationProgress,
  SkippedSegmentInfo,
} from '../pipeline/offlineOrchestrator';
import type { SegmentationPolicy } from '../segment/engine-types';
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
  type EnhancementDetectModelResult,
  type ModelDetectResultBase,
} from '../types/modelDetect';

export type EnhancementConcreteModelType = 'gtcrn' | 'dpdfnet' | 'voxlock';

export type EnhancementModelType = EnhancementConcreteModelType | 'auto';

export const ENHANCEMENT_MODEL_TYPES: readonly EnhancementModelType[] = [
  'gtcrn',
  'dpdfnet',
  'voxlock',
  'auto',
] as const;

export function isEnhancementConcreteModelType(
  value: string | undefined
): value is EnhancementConcreteModelType {
  return value === 'gtcrn' || value === 'dpdfnet' || value === 'voxlock';
}

export function isEnhancementModelType(
  value: string
): value is EnhancementModelType {
  return value === 'auto' || isEnhancementConcreteModelType(value);
}

export function resolveEnhancementEngineModelType(
  options: EnhancementInitializeOptions,
  nativeType?: string
): EnhancementConcreteModelType {
  if (isEnhancementConcreteModelType(options.modelType)) {
    return options.modelType;
  }
  if (isEnhancementConcreteModelType(nativeType)) {
    return nativeType;
  }
  return 'gtcrn';
}

export function voiceSampleFromInitOptions(
  options: EnhancementInitializeOptions
): OfflineAudioBufferIdSource | undefined {
  if (options.modelType !== 'voxlock') {
    return undefined;
  }
  return options.voiceSample;
}

export type EnhancementInitializeOptionsShared = {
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

type EnhancementVoiceSampleInitFor<T extends EnhancementConcreteModelType> =
  T extends 'voxlock'
    ? {
        /**
         * Optional VoxLock enroll clip. Applied via `setVoiceSample` after
         * native Create. Omitted keeps auto-enroll from the input. PCM
         * `OfflineAudioBuffer` only — not a file path and not on `customConfig`.
         */
        voiceSample?: OfflineAudioBufferIdSource;
      }
    : { voiceSample?: never };

export type EnhancementAutoInitializeOptionsAuto =
  EnhancementInitializeOptionsShared & {
    initMode?: 'auto';
    modelSource: FileSource;
    quantization?: QuantizationPreference;
    modelType?: 'auto';
    voiceSample?: never;
  };

export type EnhancementAutoInitializeOptionsGtcrn =
  EnhancementInitializeOptionsShared & {
    initMode?: 'auto';
    modelSource: FileSource;
    quantization?: QuantizationPreference;
    modelType: 'gtcrn';
    voiceSample?: never;
  };

export type EnhancementAutoInitializeOptionsDpdfnet =
  EnhancementInitializeOptionsShared & {
    initMode?: 'auto';
    modelSource: FileSource;
    quantization?: QuantizationPreference;
    modelType: 'dpdfnet';
    voiceSample?: never;
  };

export type EnhancementAutoInitializeOptionsVoxlock =
  EnhancementInitializeOptionsShared &
    EnhancementVoiceSampleInitFor<'voxlock'> & {
      initMode?: 'auto';
      modelSource: FileSource;
      quantization?: QuantizationPreference;
      modelType: 'voxlock';
    };

export type EnhancementAutoInitializeOptions =
  | EnhancementAutoInitializeOptionsAuto
  | EnhancementAutoInitializeOptionsGtcrn
  | EnhancementAutoInitializeOptionsDpdfnet
  | EnhancementAutoInitializeOptionsVoxlock;

export type EnhancementCustomInitializeOptions<
  T extends EnhancementConcreteModelType = EnhancementConcreteModelType
> = {
  [K in T]: EnhancementInitializeOptionsShared &
    EnhancementVoiceSampleInitFor<K> & {
      initMode: 'custom';
      modelType: K;
      customConfig: import('./customConfig').EnhancementCustomConfigByModelType[K];
    };
}[T];

export type EnhancementInitializeOptions =
  | EnhancementAutoInitializeOptions
  | EnhancementCustomInitializeOptions;

export interface EnhanceSegmentationConfig {
  mode?: 'off' | 'manual' | 'auto';
  policy?: SegmentationPolicy;
}

export interface EnhanceOptions {
  segmentation?: EnhanceSegmentationConfig;
  errorRecovery?: ErrorRecoveryStrategy;
  maxRetriesPerSegment?: number;
  retryExhaustedFallback?: 'abort' | 'skip';
  onProgress?: (progress: OrchestrationProgress) => void;
  overlapSamples?: number;
  /**
   * With segmentation: keep `audioOut` on the input's timeline (same length).
   * Time no segment covers is the untouched input (`fill: 'input'`, default)
   * or silence; seams are crossfaded (`crossfadeUs`, default 10 000).
   * Without it the cleaned segments are joined back to back.
   */
  preserveTiming?: boolean | AudioPreserveTimingOptions;
  /**
   * Stops the call. Checked before the call and before each segment and retry; a segment that is already running
   * finishes first. On abort the promise rejects with `code:
   * 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`) and `audioOut` stays empty.
   */
  signal?: AbortSignal;
}

export interface EnhancementResult {
  status: 'complete' | 'partial' | 'failed';
  totalSegments: number;
  completedSegments: number;
  skippedSegments: SkippedSegmentInfo[];
  failedSegment?: FailedSegmentInfo;
  processingTimeMs: number;
  /** Where each input segment is in `audioOut` (segmented runs). */
  timeline?: AudioToAudioTimelineSegment[];
}

/**
 * Live-pipeline options for enhancement. Policy evaluator is restricted to
 * `continuous_frames` — see `sub-06-enhancement-live-overload.md`.
 */
export interface EnhancementLivePipelineOptions
  extends LiveOfflinePipelineBaseOptions {
  segmentation: {
    /** Required. Must be a `continuous_frames` policy. */
    policy: SegmentationPolicy & { evaluator: 'continuous_frames' };
    mode?: 'auto';
  };

  /**
   * Optional mirror of every committed audio chunk (per `continuous_frames`
   * checkpoint). Same constraints as STT's `onSegment`.
   */
  onSegment?: (segment: SpeechSegment) => void;
}

type EnhancementEngineCore<F extends EnhancementConcreteModelType> = {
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
  readonly modelType: F;
  /**
   * Read-only input offline buffer; writes denoised PCM into empty `audioOut`.
   * Both arguments must resolve to offline audio buffer ids (`off_*`).
   * `audioIn` must be populated; `audioOut` must be empty (created via `createEmptyOfflineAudioBuffer`).
   * @throws {Error} `ENHANCEMENT_FAILED` — native enhance failed.
   * @throws {Error} `ENHANCEMENT_BUFFER_NOT_FOUND` — input or output buffer is unknown.
   * @throws {Error} `ENHANCEMENT_BUFFER_KIND_MISMATCH` — buffer is not the required offline kind.
   * @throws {Error} `ENHANCEMENT_BUFFER_EMPTY` — input audio has no samples.
   * @throws {Error} `ENHANCEMENT_OUTPUT_NOT_EMPTY` — `audioOut` already has samples.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted before the call, a segment or a retry started (`name: 'AbortError'`).
   * @throws {Error} `ENHANCEMENT_OUT_OF_MEMORY` — native ran out of memory.
   */
  enhance(
    audioIn: OfflineAudioBufferIdSource,
    audioOut: OfflineAudioBufferIdSource,
    options?: EnhanceOptions
  ): Promise<EnhancementResult>;

  /**
   * Live overload on the offline enhancement engine.
   * Consumes committed speech chunks from a live input buffer and writes
   * denoised committed chunks to a live audio output buffer.
   * Restricted to `continuous_frames` segmentation policies.
   * @throws {Error} `ENHANCEMENT_INVALID_ARGUMENT` — live/offline overload mismatch.
   * @throws {Error} `ENHANCEMENT_FAILED` — native pipeline failed.
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy, `attachedSegmentationEngineId` or `segmentLiveBufferId`.
   * @throws {Error} `ENHANCEMENT_BUFFER_NOT_FOUND` — live audio or segment buffer is unknown or released.
   * @throws {Error} `ENHANCEMENT_BUFFER_KIND_MISMATCH` — a buffer is not the required kind.
   * @throws {Error} `ENHANCEMENT_BUFFER_NOT_RECORDING` — the live audio input or output is not recording.
   * @throws {Error} `ENHANCEMENT_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   * @throws {Error} `ENHANCEMENT_SAMPLE_RATE_MISMATCH` — the output sample rate differs from the input rate.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `SEGMENTATION_BUFFER_NOT_RECORDING` — with `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches.
   */
  enhance(
    audioIn: LiveAudioBufferIdSource,
    audioOut: LiveAudioBufferIdSource,
    options: EnhancementLivePipelineOptions
  ): Promise<EnhancementPipelineHandle>;

  getSampleRate(): Promise<number>;
  destroy(): Promise<void>;
};

export type EnhancementEngineOf<F extends EnhancementConcreteModelType> =
  EnhancementEngineCore<F> &
    (F extends 'voxlock'
      ? {
          /**
           * Lock a VoxLock engine to a specific voice from an offline PCM buffer.
           * Resamples to the model rate and keeps the loudest stretch of the model's voice
           * sample length in the first 30 seconds. Create still auto-enrolls from the input until
           * this is called.
           * Also available at create as `voiceSample`; `customConfig` stays model files only.
           * @throws {Error} `ENHANCEMENT_INVALID_ARGUMENT` — clip shorter than the model's voice sample length after resample.
           * @throws {Error} `ENHANCEMENT_OUT_OF_MEMORY` — native ran out of memory preparing the clip.
           * @throws {Error} `ENHANCEMENT_PROVIDER_FAILED` — the streaming engine failed on a provider other than cpu.
           * @throws {Error} `ENHANCEMENT_FAILED` — the engine could not prepare the clip for another reason.
           * @throws {Error} `ENHANCEMENT_BUFFER_NOT_FOUND` — buffer is unknown.
           * @throws {Error} `ENHANCEMENT_BUFFER_KIND_MISMATCH` — buffer is not `off_*`.
           * @throws {Error} `ENHANCEMENT_BUFFER_EMPTY` — buffer has no samples.
           */
          setVoiceSample(buffer: OfflineAudioBufferIdSource): Promise<void>;
        }
      : { setVoiceSample?: never });

/** A real union so `engine.modelType === 'voxlock'` narrows. */
export type EnhancementEngine = {
  [F in EnhancementConcreteModelType]: EnhancementEngineOf<F>;
}[EnhancementConcreteModelType];

/** Maps `createEnhancement({ modelType })` onto a family-typed engine. */
export type EnhancementEngineForInit<O extends EnhancementInitializeOptions> =
  O extends { modelType: infer T }
    ? T extends EnhancementConcreteModelType
      ? EnhancementEngineOf<T>
      : EnhancementEngine
    : EnhancementEngine;
