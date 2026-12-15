import type { LiveAudioBufferIdSource } from '../audiobuffer/types';
import type { StreamingPipelineHandle } from '../audiobuffer/streamingPipelineTypes';
import type { QuantizationPreference } from '../download/types';
import type { FileSource } from '../fileio/types';
import type { LiveTextBufferIdSource } from '../textbuffer/types';
import type { KwsCustomConfig } from './customConfig';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

/** Concrete KWS pack family (online zipformer2 transducer). */
export type KwsConcreteModelType = 'transducer';

export type KwsModelType = KwsConcreteModelType | 'auto';

export const KWS_MODEL_TYPES: readonly KwsModelType[] = [
  'transducer',
  'auto',
] as const;

/** Shared tuning / runtime fields for auto and custom init. */
export type KwsInitializeOptionsShared = {
  /**
   * Optional keyword file as a {@link FileSource} (a plain path string rejects with
   * `KWS_INVALID_ARGUMENT`). Tokens must match the pack `tokens.txt`.
   * Applied on each `spot` via `createStream` (not KeywordSpotter construction —
   * that path can abort the process on OOV). Prefer `spot({ keywords })` for
   * per-session overrides. See docs/kws-streaming.md and KNOWN_ISSUES.
   */
  keywordsPath?: FileSource;
  /** Keyword boosting score; a negative score is valid and passed through. Default: 1.5 */
  keywordsScore?: number;
  /** Trigger threshold, passed through as given. Default: 0.25 */
  keywordsThreshold?: number;
  /** Required trailing blanks before finalizing a hit (whole number, below 0 takes the default). Default: 2 */
  numTrailingBlanks?: number;
  /** Maximum active decoding paths (whole number, below 1 takes the default). Default: 4 */
  maxActivePaths?: number;
  /** Native inference thread count (whole number, below 1 takes the default). Default: 1 */
  numThreads?: number;
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;
  /** Enable native model debug logging. Default: false */
  debug?: boolean;
};

/** Auto mode: scan a model directory for encoder/decoder/joiner/tokens/keywords. */
export type KwsAutoInitializeOptions = KwsInitializeOptionsShared & {
  initMode?: 'auto';
  /** Directory-backed KWS model source. */
  modelSource: FileSource;
  /** Quantization preference used while detecting model files. */
  quantization?: QuantizationPreference;
};

/** Custom mode: supply explicit FileSources for each required pack path. */
export type KwsCustomInitializeOptions = KwsInitializeOptionsShared & {
  initMode: 'custom';
  modelType: KwsConcreteModelType;
  customConfig: KwsCustomConfig;
};

/**
 * Configuration for KWS initialization. Discriminated by `initMode`:
 * auto mode scans a model directory; custom mode supplies explicit paths.
 */
export type KwsInitializeOptions =
  | KwsAutoInitializeOptions
  | KwsCustomInitializeOptions;

/** One keyword hit emitted by `spot` / `onKeyword` (also committed to LiveTextBuffer). */
export interface KeywordDetection {
  /** Matched keyword label (from keywords.txt / stream override). */
  keyword: string;
  /** Token sequence for the hit (model inventory pieces). Empty when native omits tokens. */
  tokens: string[];
  /**
   * Start time of each token in µs on the stream. Empty when native omits
   * timestamps.
   */
  timestampsUs: number[];
  /**
   * Keyword start in µs on the stream when the native result exposes it.
   * Present on iOS (sherpa C-API `start_time`). On Android the Kotlin
   * `KeywordSpotterResult` has no start-time field, so this is usually omitted.
   */
  startUs?: number;
}

/** Options for a single `spot(...)` streaming session. */
export interface KwsPipelineOptions {
  /**
   * Samples per drain from the live audio ring. Native default is 1600 (~100ms @ 16 kHz); a value
   * <= 0 also gives 1600. A value that is not a whole number, or above 30 s of audio at the model
   * rate, rejects the start with `KWS_INVALID_ARGUMENT`.
   */
  chunkSize?: number;
  /**
   * Optional per-session keywords override (sherpa `createStream(keywords)`).
   * Same textual format as a `keywords.txt` body (one or more lines). Omit or
   * empty to use the keywords file from engine init. Changing phrases mid-session:
   * `pipeline.stop()` then `spot(..., { keywords })` again — no engine destroy.
   */
  keywords?: string;
  /**
   * Fired for each keyword hit (also committed to the live text buffer as
   * `source=kws_stream`). `segmentIndex` is the committed LiveTextBuffer segment index.
   */
  onKeyword?: (event: KeywordDetection & { segmentIndex: number }) => void;
}

/**
 * Initialized native KWS engine with real streaming `spot(...)`.
 */
export interface KwsEngine {
  /** Native instance id for this engine (TurboModule / unload key). */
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
   * Start real streaming keyword spotting.
   * Reads continuously from `audioIn`, commits hits to `textOut`, and returns a
   * shared streaming pipeline handle (`stop` / `flush` / `reset` / `completed`).
   *
   * `textOut` uses the normal LiveTextBuffer defaults (including spooling on/auto).
   * That is fine when you later want `fullIfSpooled` / offline transfer of hit history.
   * If you only consume `onKeyword` / `onSegment` and do not need spool replay, create
   * the buffer with `spooling: { mode: 'off' }` to avoid disk I/O on each hit — same
   * LiveTextBuffer default as STT/VAD; KWS does not override it.
   * @throws {Error} `KWS_INSTANCE_NOT_FOUND` — engine was destroyed or its re-init failed.
   * @throws {Error} `KWS_BUFFER_NOT_FOUND` — live audio or text buffer is unknown or released.
   * @throws {Error} `KWS_BUFFER_KIND_MISMATCH` — buffer is not the required live kind.
   * @throws {Error} `KWS_BUFFER_NOT_RECORDING` — live buffer is not recording.
   * @throws {Error} `KWS_SAMPLE_RATE_MISMATCH` — audio sample rate does not match the model.
   * @throws {Error} `KWS_PIPELINE_ALREADY_RUNNING` — another spot pipeline is already active.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live buffer was moved into an offline buffer before the pipeline started or while it ran.
   * @throws {Error} `KWS_OUT_OF_MEMORY` — native ran out of memory; the pipeline stops and `completed` rejects with it.
   * @throws {Error} `KWS_INTERNAL_ERROR` — the pipeline worker failed; `completed` rejects with it.
   * @throws {Error} `PIPELINE_FAILED` — the pipeline could not be started. It is also the `completed` fallback code, used only when native sends no code.
   */
  spot(
    audioIn: LiveAudioBufferIdSource,
    textOut: LiveTextBufferIdSource,
    options?: KwsPipelineOptions
  ): Promise<StreamingPipelineHandle & { instanceId: string }>;
  /** Stop any active pipeline and unload the native KeywordSpotter. Idempotent. */
  destroy(): Promise<void>;
}
