import type { FileSource } from '../fileio/types';
import type {
  OfflineAudioBufferRef,
  OfflineBufferHandle,
  LiveAudioBufferIdSource,
} from '../audiobuffer/types';
import type {
  OfflineTextBufferRef,
  OfflineTextBufferHandle,
  LiveTextBufferIdSource,
} from '../textbuffer/types';
import type {
  ErrorRecoveryStrategy,
  FailedSegmentInfo,
  OrchestrationProgress,
  SkippedSegmentInfo,
} from '../pipeline/offlineOrchestrator';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { SegmentLinkMapRef } from '../segment/segment-link';
import type { LiveOfflinePipelineBaseOptions } from '../livePipeline';
import type { SttPipelineHandle } from './streamingTypes';
import type { TextSegment } from '../segment/segment';

/**
 * Supported STT model types.
 * Must match ParseSttModelType() in android/.../sherpa-onnx-model-detect-stt.cpp.
 */
import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

export type SttModelType =
  | 'transducer'
  | 'nemo_transducer'
  | 'paraformer'
  | 'nemo_ctc'
  | 'wenet_ctc'
  | 'sense_voice'
  | 'zipformer_ctc'
  | 'ctc'
  | 'whisper'
  | 'funasr_nano'
  | 'qwen3_asr'
  | 'cohere_transcribe'
  | 'fire_red_asr'
  | 'moonshine'
  | 'moonshine_v2'
  | 'dolphin'
  | 'canary'
  | 'omnilingual'
  | 'medasr'
  | 'telespeech_ctc'
  | 'tone_ctc'
  | 'auto';

/** Concrete offline STT model types (excludes `'auto'`). */
export type SttConcreteModelType = Exclude<SttModelType, 'auto'>;

/** Shared STT init fields for auto and custom modes. */
export interface SttInitializeOptionsBase {
  /** Enable debug logging. Default: false */
  debug?: boolean;
  hotwordsFile?: FileSource;
  /** Hotwords score (any number, negative values included). Default: 1.5 */
  hotwordsScore?: number;
  /**
   * How hotword phrases are split into model tokens (transducer / nemo_transducer).
   * Use `'bpe'` for BPE-token models (most English models) and `'cjkchar+bpe'` for mixed
   * Chinese + English models. Default (omitted): sherpa-onnx default `'cjkchar'`.
   * `'bpe'` and `'cjkchar+bpe'` need a BPE vocabulary: `bpeVocab`, `customConfig.bpeVocab`, or a
   * `bpe.vocab` found in the model directory (auto init); init fails when none is available.
   */
  modelingUnit?: 'cjkchar' | 'bpe' | 'cjkchar+bpe';
  /**
   * BPE vocabulary (`bpe.vocab`) used with `modelingUnit` `'bpe'` / `'cjkchar+bpe'`.
   * Wins over `customConfig.bpeVocab` and over a `bpe.vocab` found in the model directory.
   */
  bpeVocab?: FileSource;
  /** Inference threads (whole number, below 1 = the default). Default: 1 */
  numThreads?: number;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  ruleFsts?: FileSource | readonly FileSource[];
  ruleFars?: FileSource | readonly FileSource[];
  /**
   * Feature extraction dither (number ≥ 0; negative rejects with STT_INVALID_ARGUMENT). Accepted;
   * currently has no effect on either platform (the sherpa-onnx C/CXX API has no `dither` on
   * `FeatureConfig`). Default: 0.0
   */
  dither?: number;
  modelOptions?: SttModelOptions;
}

/** Automatic model detection from a model directory (default). */
export interface SttAutoInitializeOptions extends SttInitializeOptionsBase {
  initMode?: 'auto';
  modelSource: FileSource;
  quantization?: QuantizationPreference;
  modelType?: SttModelType;
}

/** Explicit per-file model layout; skips native auto-detection. */
export interface SttCustomInitializeOptions<
  T extends SttConcreteModelType = SttConcreteModelType
> extends SttInitializeOptionsBase {
  initMode: 'custom';
  modelType: T;
  customConfig: import('./customConfig').SttCustomConfigByModelType[T];
}

export type SttInitializeOptions =
  | SttAutoInitializeOptions
  | SttCustomInitializeOptions;

/** Model types that support hotwords (contextual biasing). Transducer and NeMo transducer support hotwords in sherpa-onnx (NeMo: see k2-fsa/sherpa-onnx#3077). */
export const STT_HOTWORDS_MODEL_TYPES: readonly SttModelType[] = [
  'transducer',
  'nemo_transducer',
] as const;

/**
 * Returns true only for model types that support hotwords (transducer, nemo_transducer).
 * Use this to show/hide hotword options in the UI or to validate before init/setSttConfig.
 */
export function sttSupportsHotwords(modelType: SttModelType | string): boolean {
  return modelType === 'transducer' || modelType === 'nemo_transducer';
}

/** Runtime list of supported STT model types (must match ParseSttModelType in native). */
export const STT_MODEL_TYPES: readonly SttModelType[] = [
  'transducer',
  'nemo_transducer',
  'paraformer',
  'nemo_ctc',
  'wenet_ctc',
  'sense_voice',
  'zipformer_ctc',
  'ctc',
  'whisper',
  'funasr_nano',
  'qwen3_asr',
  'cohere_transcribe',
  'fire_red_asr',
  'moonshine',
  'moonshine_v2',
  'dolphin',
  'canary',
  'omnilingual',
  'medasr',
  'telespeech_ctc',
  'tone_ctc',
  'auto',
] as const;

/** Result of initializeStt(). decodingMethod is set when init succeeds (e.g. "greedy_search" or "modified_beam_search"; auto-set when hotwords are used). */
export interface SttInitResult {
  success: boolean;
  detectedModels: Array<{ type: string; modelDir: string }>;
  modelType?: string;
  decodingMethod?: string;
}

// ========== Model-specific options (only applied when that model type is loaded) ==========

/** Options for Whisper models. Applied only when modelType is 'whisper'. */
export interface SttWhisperModelOptions {
  /** Language code (e.g. "en", "de"). Used with multilingual models. Default: "en". */
  language?: string;
  /** "transcribe" or "translate". Default: "transcribe". With "translate", result text is English. */
  task?: 'transcribe' | 'translate';
  /** Padding at end of samples. Kotlin default 1000; C++ default -1. */
  tailPaddings?: number;
  /**
   * Token-level timestamps (cross-attention / DTW). Requires Whisper ONNX models
   * built with attention outputs (see sherpa-onnx).
   */
  enableTokenTimestamps?: boolean;
  /** Segment-level timestamps via Whisper timestamp tokens. */
  enableSegmentTimestamps?: boolean;
}

/** Options for SenseVoice models. Applied only when modelType is 'sense_voice'. */
export interface SttSenseVoiceModelOptions {
  /** Language hint. */
  language?: string;
  /** Inverse text normalization. Default: true (Kotlin), false (C++). */
  enableItn?: boolean;
}

/** Options for Canary models. Applied only when modelType is 'canary'. */
export interface SttCanaryModelOptions {
  /** Source language code. Default: "en". */
  srcLang?: string;
  /** Target language code. Default: "en". */
  tgtLang?: string;
  /** Punctuation and capitalization. Default: true. */
  enablePunctuation?: boolean;
}

/** Options for FunASR Nano models. Applied only when modelType is 'funasr_nano'. */
export interface SttFunAsrNanoModelOptions {
  /** System prompt. Default: "You are a helpful assistant." */
  systemPrompt?: string;
  /** User prompt prefix. Default: "语音转写：" */
  userPrompt?: string;
  /** Max new tokens. Default: 512. */
  maxNewTokens?: number;
  /** Temperature. Default: 1e-6. */
  temperature?: number;
  /** Top-p. Default: 0.8. */
  topP?: number;
  /** Random seed. Default: 42. */
  seed?: number;
  /** Language hint. */
  language?: string;
  /** Inverse text normalization. Default: true. */
  enableItn?: boolean;
  /** Hotwords string. */
  hotwords?: string;
}

/** Options for Qwen3 ASR models. Applied only when modelType is 'qwen3_asr'. */
export interface SttQwen3AsrModelOptions {
  /**
   * Optional comma-separated hotword phrases (UTF-8). Applied per decode via native stream option
   * `"hotwords"` — not the same as transducer `hotwordsFile`. Omit when unused.
   */
  hotwords?: string;
  /** Max total sequence length. Default: 512. */
  maxTotalLen?: number;
  /** Max new tokens to generate. Default: 128. */
  maxNewTokens?: number;
  /** Sampling temperature. Default: 1e-6. */
  temperature?: number;
  /** Top-p sampling. Default: 0.8. */
  topP?: number;
  /** Random seed. Default: 42. */
  seed?: number;
}

/** Options for Cohere Transcribe models. Applied only when modelType is 'cohere_transcribe'. */
export interface SttCohereTranscribeModelOptions {
  /** Spoken language code (e.g. en, de, zh). Default: "en". */
  language?: string;
  /** Punctuation. Default: true. */
  enablePunctuation?: boolean;
  /** Inverse text normalization. Default: true. */
  enableItn?: boolean;
}

/**
 * Model-specific STT options. Only the block for the actually loaded model type is applied;
 * others are ignored (e.g. whisper options have no effect when a paraformer model is loaded).
 */
export interface SttModelOptions {
  whisper?: SttWhisperModelOptions;
  senseVoice?: SttSenseVoiceModelOptions;
  canary?: SttCanaryModelOptions;
  funasrNano?: SttFunAsrNanoModelOptions;
  qwen3Asr?: SttQwen3AsrModelOptions;
  cohereTranscribe?: SttCohereTranscribeModelOptions;
}

// ========== STT error codes ==========

export const SttErrorCode = {
  /** A method was called after `destroy()`. */
  DESTROYED: 'STT_DESTROYED',
  /** A blank instance id, an init or `setConfig` option that is not usable, or a malformed input. */
  INVALID_ARGUMENT: 'STT_INVALID_ARGUMENT',
  /**
   * No usable engine for the instance id: never initialized, destroyed, or its re-init failed
   * (the id stays registered without an engine until an init succeeds or it is destroyed). It is
   * the one code of every use of such an id, offline and streaming, including a pipeline start.
   */
  INSTANCE_NOT_FOUND: 'STT_INSTANCE_NOT_FOUND',
  /**
   * An init or destroy of the same instance id already runs, or a running use of its engine did
   * not end within the wait: nothing was released or loaded, the engine is still usable.
   */
  INSTANCE_BUSY: 'STT_INSTANCE_BUSY',
  INIT_FAILED: 'STT_INIT_FAILED',
  DETECT_FAILED: 'STT_DETECT_FAILED',
  CONFIG_FAILED: 'STT_CONFIG_FAILED',
  TRANSCRIBE_FAILED: 'STT_TRANSCRIBE_FAILED',
  BUFFER_NOT_FOUND: 'STT_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'STT_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'STT_BUFFER_NOT_RECORDING',
  SAMPLE_RATE_MISMATCH: 'STT_SAMPLE_RATE_MISMATCH',
  /** A pipeline start while a pipeline of this engine still runs (one stream per engine). */
  PIPELINE_ALREADY_RUNNING: 'STT_PIPELINE_ALREADY_RUNNING',
  BUFFER_EMPTY: 'STT_BUFFER_EMPTY',
  INTERNAL_ERROR: 'STT_INTERNAL_ERROR',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'STT_PROVIDER_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'STT_OUT_OF_MEMORY',
  DESTROY_FAILED: 'STT_DESTROY_FAILED',
} as const;

export type SttErrorCodeValue =
  (typeof SttErrorCode)[keyof typeof SttErrorCode];

export interface SttSegmentationConfig {
  mode?: 'off' | 'manual' | 'auto';
  policy?: SegmentationPolicy;
}

export interface SttTranscribeOptions {
  segmentation?: SttSegmentationConfig;
  errorRecovery?: ErrorRecoveryStrategy;
  maxRetriesPerSegment?: number;
  retryExhaustedFallback?: 'abort' | 'skip';
  /**
   * Called at the start of each segment (and of each retry). Audio position of
   * the segment: `currentSegmentStartUs` / `currentSegmentEndUs`.
   */
  onProgress?: (progress: OrchestrationProgress) => void;
  /**
   * Called as each part finishes, with its text and position in the input
   * audio. Not called for skipped or failed segments. With
   * `segmentation.mode: 'off'` it is called once for the whole audio.
   * Errors thrown by the callback are ignored.
   */
  onSegment?: (segment: SttSegmentResult) => void;
  linkMap?: SegmentLinkMapRef;
  textSkipPlaceholder?: string;
  /**
   * Stops the call. Checked before the call and before each segment and retry; a segment that is already running
   * finishes first. On abort the promise rejects with `code:
   * 'ORCHESTRATION_CANCELLED'` (`name: 'AbortError'`) and `textOut` stays empty.
   */
  signal?: AbortSignal;
}

/** One finished part of an offline `transcribe()` run. */
export interface SttSegmentResult {
  /** 0-based position of the segment in this run. */
  segmentIndex: number;
  segmentCount: number;
  /** Position in the input audio, in µs. */
  startUs: number;
  endUs: number;
  durationUs: number;
  /** Recognized text of this segment. */
  text: string;
  /** Speech segment of the input audio (segmented runs only). */
  speechSegmentId?: string;
  /**
   * Id of the text segment this part gets in `textOut` when the run is done
   * (segmented runs only; same id as in the link map).
   */
  textSegmentId?: string;
  /** Tokens of this part (segmented runs; omitted when the model gives none). */
  tokens?: string[];
  /**
   * Start time of each token in µs from the start of the input audio, not
   * of the part (segmented runs; only set when the model gives one per token).
   */
  timestampsUs?: number[];
  /** Duration of each token in µs (segmented runs; one per token). */
  durationsUs?: number[];
  /** Language of this part (segmented runs; omitted when the model gives none). */
  lang?: string;
  /** Emotion of this part (segmented runs; omitted when the model gives none). */
  emotion?: string;
  /** Audio event of this part (segmented runs; omitted when the model gives none). */
  event?: string;
}

export interface SttTranscribeResult {
  status: 'complete' | 'partial' | 'failed';
  totalSegments: number;
  completedSegments: number;
  skippedSegments: SkippedSegmentInfo[];
  failedSegment?: FailedSegmentInfo;
  processingTimeMs: number;
  linkMap?: SegmentLinkMapRef;
}

// ========== Live pipeline options ==========

/**
 * Options for the live-overload of `SttEngine.transcribe(LiveAudio, LiveText, options)`.
 *
 * `segmentation.policy` is REQUIRED — offline weights cannot run in a live pipeline without
 * a segmentation engine driving the segment commit loop.
 * See design note: `docs/migration/liveOverload/offline-stt-live-pipeline-mandatory-segmentation.md`
 */
export interface SttLivePipelineOptions extends LiveOfflinePipelineBaseOptions {
  /**
   * Optional per-segment mirror callback. Fires once per committed text segment with the
   * recognised text. Executes on the worker thread — do not block.
   * No `onPartial` is available; the live-offline path is commit-only by design
   * (see design §7.1).
   */
  onSegment?: (segment: TextSegment) => void;
}

// ========== Engine interfaces ==========

/**
 * Instance-based STT engine returned by createStt().
 * transcribe() writes results into an OfflineTextBuffer; use TextBuffer getters to read them.
 * A second overload accepts live buffers with mandatory segmentation (live-offline path).
 */
export interface SttEngine {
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
   * Batch transcription on offline audio/text buffers.
   * Reads from an offline audio buffer and writes the final transcript to an
   * offline text output buffer.
   * @throws {Error} `STT_INVALID_ARGUMENT` — live/offline overload mismatch or bad buffers.
   * @throws {Error} `STT_TRANSCRIBE_FAILED` — native transcribe failed or live segment buffer missing.
   * @throws {Error} `STT_INSTANCE_NOT_FOUND` — engine was destroyed.
   * @throws {Error} `STT_BUFFER_NOT_FOUND` — audio or text buffer id is unknown.
   * @throws {Error} `STT_BUFFER_KIND_MISMATCH` — buffer is not the required offline/live kind.
   * @throws {Error} `STT_BUFFER_EMPTY` — input audio has no samples.
   * @throws {Error} `TEXT_ALREADY_POPULATED` — the text output buffer is already filled.
   * @throws {Error} `AUDIO_BUFFER_SOURCE_MODIFIED` — the offline audio buffer maps a file that was changed in place.
   * @throws {Error} `ORCHESTRATION_CANCELLED` — `options.signal` aborted before the call, a segment or a retry started (`name: 'AbortError'`).
   */
  transcribe(
    buffer: OfflineAudioBufferRef | OfflineBufferHandle | string,
    textOut: OfflineTextBufferRef | OfflineTextBufferHandle | string,
    options?: SttTranscribeOptions
  ): Promise<SttTranscribeResult>;

  /**
   * Live overload on the offline STT engine.
   * Consumes committed speech segments from a live audio buffer and writes
   * committed transcript segments to a live text output buffer.
   * Segmentation policy is mandatory for this path.
   * @throws {Error} `STT_INVALID_ARGUMENT` — live/offline overload mismatch or missing segmentation.
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy, `attachedSegmentationEngineId` or `segmentLiveBufferId`.
   * @throws {Error} `STT_BUFFER_NOT_FOUND` — a live audio, text or segment buffer id is unknown or released.
   * @throws {Error} `STT_BUFFER_KIND_MISMATCH` — a buffer is not the required kind.
   * @throws {Error} `STT_BUFFER_NOT_RECORDING` — the live audio input or live text output is not recording.
   * @throws {Error} `STT_PIPELINE_ALREADY_RUNNING` — this instance already runs a live pipeline.
   * @throws {Error} `STT_TRANSCRIBE_FAILED` — native pipeline failed.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `SEGMENTATION_BUFFER_NOT_RECORDING` — with `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches.
   */
  transcribe(
    audioIn: LiveAudioBufferIdSource,
    textOut: LiveTextBufferIdSource,
    options: SttLivePipelineOptions
  ): Promise<SttPipelineHandle>;

  /**
   * Update runtime recognizer config.
   * @throws {Error} `STT_CONFIG_FAILED` — native rejected the new config.
   */
  setConfig(options: SttRuntimeConfig): Promise<void>;
  destroy(): Promise<void>;
}

/**
 * Runtime config for the offline recognizer.
 * Only fields that can be updated via setConfig are included.
 */
export interface SttRuntimeConfig {
  decodingMethod?: string;
  maxActivePaths?: number;
  hotwordsFile?: FileSource;
  hotwordsScore?: number;
  blankPenalty?: number;
  ruleFsts?: FileSource | readonly FileSource[];
  ruleFars?: FileSource | readonly FileSource[];
}
