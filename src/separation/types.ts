import type { FileSource } from '../fileio/types';
import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import type { QuantizationPreference } from '../download/types';
import type { SpleeterCustomConfig, UvrCustomConfig } from './customConfig';
import type {
  AudioPreserveTimingOptions,
  AudioToAudioTimelineSegment,
  ErrorRecoveryStrategy,
  FailedSegmentInfo,
  OrchestrationProgress,
  SkippedSegmentInfo,
} from '../pipeline/offlineOrchestrator';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { SeparationPipelineHandle } from './streamingTypes';
import type { LiveOfflinePipelineBaseOptions } from '../livePipeline';
import type { SpeechSegment } from '../segment/segment';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

export type SeparationConcreteModelType = 'spleeter' | 'uvr';

export type SeparationModelType = SeparationConcreteModelType | 'auto';

export const SEPARATION_MODEL_TYPES: readonly SeparationModelType[] = [
  'spleeter',
  'uvr',
  'auto',
] as const;

export type SeparationInitializeOptionsShared = {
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

export type SeparationAutoInitializeOptions =
  SeparationInitializeOptionsShared & {
    initMode?: 'auto';
    modelSource: FileSource;
    quantization?: QuantizationPreference;
    modelType?: SeparationModelType;
  };

export type SeparationCustomInitializeOptions =
  SeparationInitializeOptionsShared &
    (
      | {
          initMode: 'custom';
          modelType: 'spleeter';
          customConfig: SpleeterCustomConfig;
        }
      | { initMode: 'custom'; modelType: 'uvr'; customConfig: UvrCustomConfig }
    );

export type SeparationInitializeOptions =
  | SeparationAutoInitializeOptions
  | SeparationCustomInitializeOptions;

export interface SeparateSegmentationConfig {
  /** `'off'` (default) = single batch call; `'auto'` = segment-wise orchestration. `'manual'` not supported offline. */
  mode?: 'off' | 'manual' | 'auto';
  policy?: SegmentationPolicy;
}

export interface SeparateOptions {
  segmentation?: SeparateSegmentationConfig;
  errorRecovery?: ErrorRecoveryStrategy;
  maxRetriesPerSegment?: number;
  retryExhaustedFallback?: 'abort' | 'skip';
  /**
   * Progress. Segmented (`mode: 'auto'`): at the start of each segment and retry. Single pass
   * (`mode: 'off'`): `fraction: 0` at the start, then while native code runs about one event per
   * percent (`currentSegment` / `totalSegments` are upstream's chunk counts: UVR chunks,
   * Spleeter 512-frame chunks), then `fraction: 1` at the end.
   */
  onProgress?: (progress: OrchestrationProgress) => void;
  overlapSamples?: number;
  /**
   * With segmentation: keep every stem on the input's timeline (same length).
   * Time no segment covers is filled in every stem: the untouched input
   * (`fill: 'input'`, default) or silence (`'silence'` keeps the stems
   * separable there). Seams are crossfaded (`crossfadeUs`, default 10 000).
   */
  preserveTiming?: boolean | AudioPreserveTimingOptions;
  /**
   * Stops the call. Checked before the call and before each segment and retry; a segment that is already running
   * finishes first; a native pass cannot be stopped (upstream ignores the progress callback's return value), so currently, with `segmentation.mode: 'off'`, only an abort before the start has an effect. On abort the promise rejects with `code:
   * 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`) and `audioOuts` stays empty.
   */
  signal?: AbortSignal;
}

export interface SeparationResult {
  status: 'complete' | 'partial' | 'failed';
  totalSegments: number;
  completedSegments: number;
  skippedSegments: SkippedSegmentInfo[];
  failedSegment?: FailedSegmentInfo;
  processingTimeMs: number;
  /** Where each input segment is in the stems (segmented runs). */
  timeline?: AudioToAudioTimelineSegment[];
}

export type SeparationStemIndex = 0 | 1;

export const SEPARATION_STEM_LABELS: readonly ['vocals', 'accompaniment'] = [
  'vocals',
  'accompaniment',
] as const;

export type SeparationEngineInfo = {
  instanceId: string;
  modelType: SeparationConcreteModelType;
  sampleRate: number;
  numStems: number;
};

export interface SeparationEngine {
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
   * Offline batch separation (Enhancement-shaped API).
   * Default `segmentation.mode: 'off'` → single native batch call; `'auto'` → segment orchestration.
   * @throws {Error} `SEPARATION_INVALID_ARGUMENT` — stem count, sample rate, or buffers are invalid.
   * @throws {Error} `SEPARATION_FAILED` — native separate failed.
   * @throws {Error} `SEPARATION_BUFFER_NOT_FOUND` — input or output buffer is unknown.
   * @throws {Error} `SEPARATION_BUFFER_KIND_MISMATCH` — buffer is not the required offline kind.
   * @throws {Error} `SEPARATION_BUFFER_EMPTY` — input audio has no samples.
   * @throws {Error} `SEPARATION_OUTPUT_NOT_EMPTY` — an output buffer already has samples.
   * @throws {Error} `SEPARATION_STEM_COUNT_MISMATCH` — `audioOuts.length` does not match the model.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted before the call, a segment or a retry started (`name: 'AbortError'`).
   * @throws {Error} `SEPARATION_OUT_OF_MEMORY` — native ran out of memory.
   */
  separate(
    audioIn: OfflineAudioBufferIdSource,
    audioOuts: readonly OfflineAudioBufferIdSource[],
    options?: SeparateOptions
  ): Promise<SeparationResult>;

  /**
   * Live overload on the offline separation engine — mandatory `continuous_frames` segmentation.
   * @throws {Error} `SEPARATION_INVALID_ARGUMENT` — live/offline overload mismatch or bad stem count.
   * @throws {Error} `SEPARATION_FAILED` — native pipeline failed.
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy, `attachedSegmentationEngineId` or `segmentLiveBufferId`.
   * @throws {Error} `SEPARATION_BUFFER_NOT_FOUND` — live audio or segment buffer is unknown or released.
   * @throws {Error} `SEPARATION_BUFFER_KIND_MISMATCH` — a buffer is not the required kind.
   * @throws {Error} `SEPARATION_BUFFER_NOT_RECORDING` — the live audio input or a stem output is not recording.
   * @throws {Error} `SEPARATION_PIPELINE_ALREADY_RUNNING` — a running pipeline of this engine did not stop in time to be replaced.
   * @throws {Error} `SEPARATION_SAMPLE_RATE_MISMATCH` — a stem output sample rate differs from the input rate.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `SEGMENTATION_BUFFER_NOT_RECORDING` — with `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches.
   */
  separate(
    audioIn: LiveAudioBufferIdSource,
    audioOuts: readonly LiveAudioBufferIdSource[],
    options: SeparationLivePipelineOptions
  ): Promise<SeparationPipelineHandle>;

  /**
   * Native model sample rate.
   * @throws {Error} `SEPARATION_FAILED` — native query failed.
   */
  getSampleRate(): Promise<number>;
  /**
   * Number of stems this model writes.
   * @throws {Error} `SEPARATION_FAILED` — native query failed.
   */
  getNumStems(): Promise<number>;
  destroy(): Promise<void>;
}

/** Live-pipeline options for `separate(Live, Live[], …)`. */
export interface SeparationLivePipelineOptions
  extends LiveOfflinePipelineBaseOptions {
  segmentation: {
    policy: SegmentationPolicy & { evaluator: 'continuous_frames' };
    mode?: 'auto';
  };
  onSegment?: (segment: SpeechSegment) => void;
}

export type { SeparationPipelineHandle };

export {
  DETECTION_SOURCES,
  isDetectionSource,
  type DetectionSource,
  type DetectedModelEntry,
  type SeparationDetectModelResult,
  type ModelDetectResultBase,
} from '../types/modelDetect';
