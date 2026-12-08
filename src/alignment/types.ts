import type { FileSource } from '../fileio/types';
import type { QuantizationPreference } from '../download/types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { OfflineSegmentBufferIdSource } from '../segmentbuffer/types';
import type { SegmentLinkMapRef } from '../segment/segment-link';
import type { OfflineTextBufferIdSource } from '../textbuffer/types';
import type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

/** Concrete alignment model type (custom init). Currently only char-CTC wav2vec2-family packs. */
export type AlignmentConcreteModelType = 'wav2vec2';

/** Alignment model type for detect and auto init; `'auto'` detects it. */
export type AlignmentModelType = AlignmentConcreteModelType | 'auto';

export const ALIGNMENT_MODEL_TYPES: readonly AlignmentModelType[] = [
  'wav2vec2',
  'auto',
] as const;

export type AlignmentAccurateModelAuto = {
  initMode?: 'auto';
  modelSource: FileSource;
  quantization?: QuantizationPreference;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  numThreads?: number;
};

export type AlignmentAccurateModelCustom = {
  initMode: 'custom';
  modelType: AlignmentConcreteModelType;
  customConfig: import('./customConfig').AlignmentCustomConfig;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  numThreads?: number;
};

export type AlignmentAccurateModelConfig =
  | AlignmentAccurateModelAuto
  | AlignmentAccurateModelCustom;

/** Subtitle/timestamp granularity (character only with `accurate`). */
export type AlignmentGranularity = 'sentence' | 'word' | 'character';

/**
 * Engine-agnostic timeline for **estimated** mode: one sample count per text segment
 * after splitting `text` with `granularity` (`sentence` or `word`).
 */
export interface AlignmentChunkTimeline {
  sampleRate: number;
  segmentSampleCounts: readonly number[];
}

export interface AlignmentVadSegmentationConfig {
  source: 'vad';
  segmentBuffer: OfflineSegmentBufferIdSource;
  /** Minimum required speech anchors before constrained accurate execution starts. Default: 2 */
  minAnchors?: number;
}

export type AlignmentMappingStrategy = 'asr_mediated' | 'chunked_forced_ctc';

export interface AlignmentAsrConfig {
  hypothesisTextBuffer: OfflineTextBufferIdSource;
}

export type AlignmentAccurateSegmentationConfig =
  | {
      mode: 'off';
    }
  | {
      mode: 'manual';
    }
  | {
      mode: 'auto';
      anchorSegmentBuffer: OfflineSegmentBufferIdSource;
      mappingStrategy: 'asr_mediated';
      asr: AlignmentAsrConfig;
    }
  | {
      mode: 'auto';
      anchorSegmentBuffer: OfflineSegmentBufferIdSource;
      mappingStrategy: 'chunked_forced_ctc';
      asr?: never;
    };

export type AlignmentTimingMode =
  | 'proportional'
  | 'estimated'
  | 'aligned'
  | 'accurate'
  | 'vad';

export type AlignmentProgressCallbacks = {
  /**
   * Fires at the start of a coarse progress step.
   *
   * This callback follows offline orchestrator semantics and is not sample-accurate.
   * Alignment warnings remain the source for quality diagnostics.
   */
  onProgress?: (progress: OrchestrationProgress) => void;
};

export type AlignmentCancelOptions = {
  /**
   * Stops the call. Checked before the call and, for `accurate` with
   * `segmentation.mode: 'auto'`, before each anchor and each retry; an anchor
   * that is already running finishes first. The other modes run one native
   * pass, so only an abort before it starts has an effect. On abort the
   * promise rejects with `code: 'ORCHESTRATION_CANCELLED'`
   * (`name: 'AbortError'`), the SDK releases its temporary buffers and link
   * map and `segmentOut` stays empty.
   */
  signal?: AbortSignal;
};

export interface AlignTextToAudioWriteResult {
  outputSegmentBufferId: string;
  segmentsWritten: number;
  /**
   * Provider of the attempt that created the alignment model, as a bare name; see
   * `ExecutionProvider`. Set when an accurate run used the alignment model.
   */
  executionProvider?: ExecutionProvider;
  /**
   * Every attempt that created the alignment model, in order; see `ProviderRequest`.
   * Set together with `executionProvider`.
   */
  providerAttempts?: readonly ProviderAttempt[];
  /**
   * True when this call created (or rebuilt) the native alignment session, so its time includes
   * the session init (a cold call); false when it reused the cached session (a warm call) or
   * used no alignment model. The session is process-wide (all engines, kept after `destroy()`)
   * and keyed by model path, the requested `provider` string and `numThreads`: aligning with
   * model A, then B, then A again creates it each time, and a `['coreml', 'cpu']` request that
   * fell back to cpu is another key than `'cpu'`. A call that runs the model per anchor
   * reports true when any run created it.
   */
  sessionCreated: boolean;
  linkMap?: SegmentLinkMapRef;
  warningCode?: string;
  warnings?: AlignmentWarning[];
  vadAnchorCount?: number;
  minAnchorsApplied?: number;
}

export type AlignmentWarningCode =
  | 'ALIGNMENT_PARTIAL_COVERAGE'
  | 'ALIGNMENT_LOW_CONFIDENCE_UNIT_PRESENT'
  | 'ALIGNMENT_ANCHOR_NO_PROGRESS'
  | 'ALIGNMENT_UNALIGNABLE_TEXT_SKIPPED'
  | 'ALIGNMENT_RESIDUAL_TOKENS_REMAINING';

export interface AlignmentWarning {
  code: AlignmentWarningCode;
  message: string;
}

/** Proportional: duration × text-weight only; no external chunks, no alignment model. */
export type AlignTextToAudioOptionsProportional = {
  mode: 'proportional';
  granularity?: 'sentence' | 'word';
  language?: string;
  segmentation?: never;
} & AlignmentProgressCallbacks &
  AlignmentCancelOptions;

/** Estimated: segment sample counts from synthesis, STT, or other engines. */
export type AlignTextToAudioOptionsEstimated = {
  mode: 'estimated';
  chunks: AlignmentChunkTimeline;
  granularity?: 'sentence' | 'word';
  language?: string;
  segmentation?: never;
} & AlignmentProgressCallbacks &
  AlignmentCancelOptions;

type AlignTextToAudioOptionsAccurateBase =
  | ({
      mode: 'accurate';
      granularity?: AlignmentGranularity;
      language?: string;
      segmentation?: {
        mode: 'off';
      };
    } & AlignmentAccurateModelConfig)
  | ({
      mode: 'accurate';
      granularity?: 'sentence' | 'word';
      language?: string;
      segmentation: Extract<
        AlignmentAccurateSegmentationConfig,
        { mode: 'auto' }
      >;
    } & AlignmentAccurateModelConfig);

/** Accurate: wav2vec2 CTC forced alignment. */
export type AlignTextToAudioOptionsAccurate =
  AlignTextToAudioOptionsAccurateBase &
    AlignmentProgressCallbacks &
    AlignmentCancelOptions;

/** VAD standalone: segment-buffer anchored timing without CTC alignment model. */
export type AlignTextToAudioOptionsVad = {
  mode: 'vad';
  granularity?: 'sentence' | 'word';
  language?: string;
  segmentation: AlignmentVadSegmentationConfig;
} & AlignmentProgressCallbacks &
  AlignmentCancelOptions;

export type AlignTextToAudioOptions =
  | AlignTextToAudioOptionsProportional
  | AlignTextToAudioOptionsEstimated
  | AlignTextToAudioOptionsAccurate
  | AlignTextToAudioOptionsVad;

export type { OrchestrationProgress };

/**
 * `alignTextToAudio` overloads by `options.mode`. No catch-all union — hover
 * shows only the codes for the mode you call (same pattern as STT `transcribe`).
 */
export interface AlignTextToAudioFn {
  /**
   * Duration × text-weight. No model, no VAD.
   * @throws {Error} `ALIGNMENT_DESTROYED` — called after `destroy()`.
   * @throws {Error} `ALIGNMENT_OPTIONS_INVALID` — options are malformed.
   * @throws {Error} `ALIGNMENT_GRANULARITY_INVALID` — not `sentence` or `word`.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_NOT_FOUND` — text buffer is unknown.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_KIND_MISMATCH` — text buffer is not offline.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_EMPTY` — text buffer has no content.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_KIND_MISMATCH` — audio buffer is not offline.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `ALIGNMENT_FAILED` — native proportional align failed.
   * @throws {Error} `ALIGNMENT_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  (
    textIn: OfflineTextBufferIdSource,
    audioIn: OfflineAudioBufferIdSource,
    segmentOut: OfflineSegmentBufferIdSource,
    options: AlignTextToAudioOptionsProportional
  ): Promise<AlignTextToAudioWriteResult>;

  /**
   * Use caller-supplied chunk sample counts.
   * @throws {Error} `ALIGNMENT_DESTROYED` — called after `destroy()`.
   * @throws {Error} `ALIGNMENT_OPTIONS_INVALID` — `chunks` or options are malformed.
   * @throws {Error} `ALIGNMENT_GRANULARITY_INVALID` — not `sentence` or `word`.
   * @throws {Error} `ALIGNMENT_CHUNKS_MISSING` — native estimated path has no sample counts.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_NOT_FOUND` — text buffer is unknown.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_KIND_MISMATCH` — text buffer is not offline.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_EMPTY` — text buffer has no content.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_KIND_MISMATCH` — audio buffer is not offline.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `ALIGNMENT_FAILED` — native estimated align failed.
   * @throws {Error} `ALIGNMENT_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  (
    textIn: OfflineTextBufferIdSource,
    audioIn: OfflineAudioBufferIdSource,
    segmentOut: OfflineSegmentBufferIdSource,
    options: AlignTextToAudioOptionsEstimated
  ): Promise<AlignTextToAudioWriteResult>;

  /**
   * VAD-anchored timing, no CTC model.
   * @throws {Error} `ALIGNMENT_DESTROYED` — called after `destroy()`.
   * @throws {Error} `ALIGNMENT_OPTIONS_INVALID` — `segmentation` is missing or malformed.
   * @throws {Error} `ALIGNMENT_GRANULARITY_INVALID` — not `sentence` or `word`.
   * @throws {Error} `ALIGNMENT_FAILED` — VAD helper failed or segmentation is missing.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — `segmentation.mode` is `manual`.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_NOT_FOUND` — text buffer is unknown.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_KIND_MISMATCH` — text buffer is not offline.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_EMPTY` — text buffer has no content.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_KIND_MISMATCH` — audio buffer is not offline.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `ALIGNMENT_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  (
    textIn: OfflineTextBufferIdSource,
    audioIn: OfflineAudioBufferIdSource,
    segmentOut: OfflineSegmentBufferIdSource,
    options: AlignTextToAudioOptionsVad
  ): Promise<AlignTextToAudioWriteResult>;

  /**
   * wav2vec2 CTC (`accurate`). Linker / forced-CTC / native only on this path.
   * @throws {Error} `ALIGNMENT_DESTROYED` — called after `destroy()`.
   * @throws {Error} `ALIGNMENT_OPTIONS_INVALID` — options or accurate segmentation are malformed.
   * @throws {Error} `ALIGNMENT_GRANULARITY_INVALID` — granularity is not valid for this accurate path.
   * @throws {Error} `ALIGNMENT_MODEL_PATH_INVALID` — custom paths or `modelSource` are invalid.
   * @throws {Error} `ALIGNMENT_MODEL_MISSING` — auto mode resolved an empty model directory.
   * @throws {Error} `ALIGNMENT_MODEL_LOAD_FAILED` — alignment model could not be loaded.
   * @throws {Error} `ALIGNMENT_ASR_HYPOTHESIS_MISSING` — `asr_mediated` has no hypothesis buffer.
   * @throws {Error} `ALIGNMENT_ASR_HYPOTHESIS_MISSING_TIMESTAMPS` — hypothesis has no timestamps.
   * @throws {Error} `SEGMENTATION_POLICY_INVALID` — `segmentation.mode` is `manual`.
   * @throws {Error} `ALIGNMENT_LINKER_INPUT_INVALID` — linker inputs are malformed.
   * @throws {Error} `ALIGNMENT_LINKER_FAILED` — linker could not produce a mapping.
   * @throws {Error} `ALIGNMENT_LINKER_NO_MAPPING` — linker produced no usable mapping.
   * @throws {Error} `ALIGNMENT_ANCHOR_OUT_OF_RANGE` — an alignment anchor is outside the audio.
   * @throws {Error} `ALIGNMENT_FORCED_CTC_STUCK` — forced CTC cursor made no progress.
   * @throws {Error} `ALIGNMENT_FORCED_CTC_FAILED` — native forced CTC failed.
   * @throws {Error} `ALIGNMENT_NATIVE_ACCURATE_FAILED` — native accurate align failed.
   * @throws {Error} `ALIGNMENT_NATIVE_UNKNOWN` — native returned an unknown alignment error.
   * @throws {Error} `ALIGNMENT_PROVIDER_FAILED` — the alignment model failed under an execution provider other than cpu (`error.userInfo.provider`).
   * @throws {Error} `ALIGNMENT_CONSTRAINED_ACCURATE_FAILED` — constrained accurate pass failed.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_NOT_FOUND` — text buffer is unknown.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_KIND_MISMATCH` — text buffer is not offline.
   * @throws {Error} `ALIGNMENT_TEXT_BUFFER_EMPTY` — text buffer has no content.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_NOT_FOUND` — audio buffer is unknown.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_KIND_MISMATCH` — audio buffer is not offline.
   * @throws {Error} `ALIGNMENT_AUDIO_BUFFER_EMPTY` — audio buffer has no samples.
   * @throws {Error} `ALIGNMENT_OUT_OF_MEMORY` — native ran out of memory.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted.
   */
  (
    textIn: OfflineTextBufferIdSource,
    audioIn: OfflineAudioBufferIdSource,
    segmentOut: OfflineSegmentBufferIdSource,
    options: AlignTextToAudioOptionsAccurate
  ): Promise<AlignTextToAudioWriteResult>;
}

export type AlignmentErrorCode =
  | 'ALIGNMENT_OUT_OF_MEMORY'
  | 'ALIGNMENT_OPTIONS_INVALID'
  | 'ALIGNMENT_MODEL_PATH_INVALID'
  | 'ALIGNMENT_MODEL_LOAD_FAILED'
  | 'ALIGNMENT_GRANULARITY_INVALID'
  | 'ALIGNMENT_ASR_HYPOTHESIS_MISSING'
  | 'ALIGNMENT_ASR_HYPOTHESIS_MISSING_TIMESTAMPS'
  | 'ALIGNMENT_LINKER_INPUT_INVALID'
  | 'ALIGNMENT_LINKER_NO_MAPPING'
  | 'ALIGNMENT_LINKER_FAILED'
  | 'ALIGNMENT_ANCHOR_OUT_OF_RANGE'
  | 'ALIGNMENT_NATIVE_ACCURATE_FAILED'
  | 'ALIGNMENT_NATIVE_UNKNOWN'
  | 'ALIGNMENT_PROVIDER_FAILED'
  | 'ALIGNMENT_FORCED_CTC_FAILED'
  | 'ALIGNMENT_FORCED_CTC_STUCK'
  | 'ALIGNMENT_NOT_IMPLEMENTED'
  | 'ALIGNMENT_DESTROYED'
  | 'ALIGNMENT_INVALID_ARGUMENT';
