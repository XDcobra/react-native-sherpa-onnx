import type { FileSource } from '../fileio/types';
import type { LiveAudioBufferIdSource } from '../audiobuffer/types';
import type { LiveTextBufferIdSource } from '../textbuffer/types';
import type { StreamingPipelineHandle } from '../audiobuffer/streamingPipelineTypes';
import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

/**
 * Online (streaming) STT model types.
 * These models use OnlineRecognizer + OnlineStream in sherpa-onnx.
 * Must match the native OnlineRecognizer model config (transducer, nemo_transducer, paraformer, zipformer2_ctc, nemo_ctc, tone_ctc).
 */
export type StreamingSttConcreteModelType =
  | 'transducer'
  | 'nemo_transducer'
  | 'paraformer'
  | 'zipformer2_ctc'
  | 'nemo_ctc'
  | 'tone_ctc';

/** Online model type, or `'auto'` to detect it from the model directory. */
export type StreamingSttModelType = StreamingSttConcreteModelType | 'auto';

/** Runtime list of every `StreamingSttModelType` (`'auto'` last). */
export const STREAMING_STT_MODEL_TYPES: readonly StreamingSttModelType[] = [
  'transducer',
  'nemo_transducer',
  'paraformer',
  'zipformer2_ctc',
  'nemo_ctc',
  'tone_ctc',
  'auto',
] as const;

/**
 * Single endpoint rule.
 * Used to detect end of utterance in streaming recognition.
 */
export interface EndpointRule {
  /** If true, rule only matches when the segment contains non-silence. */
  mustContainNonSilence: boolean;
  /** Minimum trailing silence, in ms. */
  minTrailingSilenceMs: number;
  /** Minimum utterance length, in ms (e.g. max length cap). */
  minUtteranceLengthMs: number;
}

/**
 * Endpoint detection config.
 * Three rules; first match determines end of utterance.
 */
export interface EndpointConfig {
  /** Rule 1: e.g. 2.4s trailing silence, no speech required. */
  rule1?: EndpointRule;
  /** Rule 2: e.g. 1.4s trailing silence, speech required. */
  rule2?: EndpointRule;
  /** Rule 3: e.g. max utterance length 20s. */
  rule3?: EndpointRule;
}

/**
 * Options shared by auto and custom streaming STT initialization.
 */
export interface StreamingSttInitializeOptionsBase {
  /** Enable endpoint detection. Default: true */
  enableEndpoint?: boolean;
  /** Endpoint rules. Native defaults, the same on both platforms (rule1: 2.4s silence, rule2: 1.4s + speech, rule3: 20s max). A negative time is unset; a non-finite one rejects the init. */
  endpointConfig?: EndpointConfig;
  /** Decoding method. Default: 'greedy_search' */
  decodingMethod?: 'greedy_search' | 'modified_beam_search';
  /** Max active paths for beam search (whole number, below 1 = the default). Default: 4 */
  maxActivePaths?: number;
  /** Hotwords file (transducer/nemo_transducer), a {@link FileSource} like offline STT. */
  hotwordsFile?: FileSource;
  /** Hotwords score (any number, negative values included). Default: 1.5 */
  hotwordsScore?: number;
  /**
   * How hotword phrases are split into model tokens (transducer / nemo_transducer).
   * Use `'bpe'` for BPE-token models (most English models) and `'cjkchar+bpe'` for mixed
   * Chinese + English models. Default (omitted): sherpa-onnx default `'cjkchar'`.
   * `'bpe'` and `'cjkchar+bpe'` need a BPE vocabulary: `bpeVocab`, `customConfig.bpeVocab`, or a
   * `bpe.vocab` found in the model directory (auto init); init fails when none is available.
   * Hotwords only apply with `decodingMethod: 'modified_beam_search'`.
   */
  modelingUnit?: 'cjkchar' | 'bpe' | 'cjkchar+bpe';
  /**
   * BPE vocabulary (`bpe.vocab`) used with `modelingUnit` `'bpe'` / `'cjkchar+bpe'`.
   * Wins over `customConfig.bpeVocab` and over a `bpe.vocab` found in the model directory.
   */
  bpeVocab?: FileSource;
  /** Number of threads for inference (whole number, below 1 = the default). Default: 1 */
  numThreads?: number;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  /** Rule FST file(s) for ITN: one {@link FileSource} or a list, like offline STT. */
  ruleFsts?: FileSource | readonly FileSource[];
  /** Rule FAR file(s) for ITN: one {@link FileSource} or a list, like offline STT. */
  ruleFars?: FileSource | readonly FileSource[];
  /**
   * Feature extraction dither (number ≥ 0; negative rejects with STT_INVALID_ARGUMENT).
   * Accepted; currently has no effect on either platform (the sherpa-onnx C/CXX API has no
   * `dither` on `FeatureConfig`, so the library default applies). Default: 0.0
   */
  dither?: number;
  /** Blank penalty (any number, negative values included). Default: 0.0 */
  blankPenalty?: number;
  /** Enable debug logging. Default: false */
  debug?: boolean;
}

/** Auto-detect model files from a directory-backed {@link FileSource}. */
export interface StreamingSttAutoInitializeOptions
  extends StreamingSttInitializeOptionsBase {
  initMode?: 'auto';
  /** Model source configuration. */
  modelSource: FileSource;
  /** Quantization preference ('int8', 'fp16', etc.). */
  quantization?: QuantizationPreference;
  /** Online model type. Use 'auto' to detect from model directory. */
  modelType: StreamingSttModelType;
}

/** Explicit per-file paths; skips directory scan / detect. */
export interface StreamingSttCustomInitializeOptions
  extends StreamingSttInitializeOptionsBase {
  initMode: 'custom';
  /** Concrete online model type (not `'auto'`). */
  modelType: StreamingSttConcreteModelType;
  customConfig: import('./streamingCustomConfig').StreamingSttCustomConfig;
}

/**
 * Options for initializing the streaming (online) STT engine.
 */
export type StreamingSttInitializeOptions =
  | StreamingSttAutoInitializeOptions
  | StreamingSttCustomInitializeOptions;

/** Options for starting a native **streaming (online)** STT pipeline worker. */
export interface SttPipelineOptions {
  /**
   * Samples drained per worker loop. Default: 6400; a value <= 0 also gives 6400. A value that is
   * not a whole number, or above 30 s of audio at the model rate, rejects the start with
   * `STT_INVALID_ARGUMENT`. Not used by offline live-overload STT.
   */
  chunkSize?: number;
}

/** Pipeline handle returned by StreamingSttEngine.transcribe(). */
export interface SttPipelineHandle extends StreamingPipelineHandle {
  /** STT engine instance id driving this pipeline. */
  readonly instanceId: string;
}

/** Streaming STT engine in pipeline mode (live audio -> live text). */
export interface StreamingSttEngine {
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
   * Start native pipeline transcription:
   * - drains audio from a live audio buffer
   * - runs online recognizer decode loop
   * - writes partials + committed segments to a live text buffer
   * @throws {Error} `STT_INSTANCE_NOT_FOUND` — engine was destroyed, or its re-init failed.
   * @throws {Error} `STT_BUFFER_NOT_FOUND` — live audio or text buffer is unknown or released.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `STT_BUFFER_KIND_MISMATCH` — buffer is not the required live kind.
   * @throws {Error} `STT_BUFFER_NOT_RECORDING` — live buffer is not recording.
   * @throws {Error} `STT_SAMPLE_RATE_MISMATCH` — audio sample rate does not match the model.
   * @throws {Error} `STT_PIPELINE_ALREADY_RUNNING` — another transcribe pipeline is already active.
   */
  transcribe(
    audioIn: LiveAudioBufferIdSource,
    textOut: LiveTextBufferIdSource,
    options?: SttPipelineOptions
  ): Promise<SttPipelineHandle>;

  /** Release native recognizer and stop any active pipeline. */
  destroy(): Promise<void>;
}
