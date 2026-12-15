import type { FileSource } from '../fileio/types';
import type { DetectedModelEntry } from '../types/modelDetect';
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
  RetryExhaustedFallback,
  SkippedSegmentInfo,
} from '../pipeline/offlineOrchestrator';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { SegmentLinkMapRef } from '../segment/segment-link';
import type { LiveOfflinePipelineBaseOptions } from '../livePipeline';
import type { SpeechSegment } from '../segment/segment';
import type { StreamingPipelineHandle } from '../audiobuffer/streamingPipelineTypes';
import type { QuantizationPreference } from '../download/types';
import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderRequest,
} from '../provider';

/** TTS-specific pipeline handle returned by live pipeline synthesis. */
export interface TtsPipelineHandle extends StreamingPipelineHandle {
  readonly instanceId: string;
}

/**
 * Supported TTS model types.
 *
 * - 'vits': VITS models (includes Piper, Coqui, MeloTTS, MMS variants)
 * - 'matcha': Matcha models (acoustic model + vocoder)
 * - 'kokoro': Kokoro models (multi-speaker, multi-language)
 * - 'kitten': KittenTTS models (lightweight, multi-speaker)
 * - 'pocket': Pocket TTS models
 * - 'zipvoice': Zipvoice models (voice cloning capable)
 * - 'supertonic': Supertonic models
 * - 'auto': Auto-detect model type based on files present (default)
 */
export type TtsModelType =
  | 'vits'
  | 'matcha'
  | 'kokoro'
  | 'kitten'
  | 'pocket'
  | 'zipvoice'
  | 'supertonic'
  | 'auto';

/** Concrete TTS model types (excludes `'auto'`). */
export type TtsConcreteModelType = Exclude<TtsModelType, 'auto'>;

export {
  DETECTION_SOURCES,
  isDetectionSource,
  type DetectionSource,
  type DetectedModelEntry,
  type TtsDetectModelResult,
  type AlignmentDetectModelResult,
  type ModelDetectResultBase,
} from '../types/modelDetect';

/** Runtime list of supported TTS model types. */
export const TTS_MODEL_TYPES: readonly TtsModelType[] = [
  'vits',
  'matcha',
  'kokoro',
  'kitten',
  'pocket',
  'zipvoice',
  'supertonic',
  'auto',
] as const;

/** Runtime guard for model kind literals returned from native detection. */
export function isTtsModelType(s: string): s is TtsModelType {
  return (TTS_MODEL_TYPES as readonly string[]).includes(s);
}

// ========== TTS language (init vs synthesize) ==========
//
// See `languagePolicy.ts`: lexicon file at init (`lexiconLanguageId`), runtime lang
// (`synthesize({ lang })` → extra["lang"]).
//
// Lexikon-Wechsel ⇒ re-init. Runtime lang is effective for kokoro + supertonic only;
// vits/matcha/kitten ignore extra["lang"]. Detect `languages` is catalog metadata only.
// synthesize.lang does not replace lexicon file selection. espeak-ng-data is ignored.

// ========== Model-specific options (only applied when that model type is loaded) ==========

/** Options for VITS models. Applied only when modelType is 'vits'. Kotlin OfflineTtsVitsModelConfig. */
export interface TtsVitsModelOptions {
  /** Noise scale (number >= 0). Default: 0.667 */
  noiseScale?: number;
  /** Noise scale W (number >= 0). Default: 0.8 */
  noiseScaleW?: number;
  /** Length scale (number > 0). Default: 1.0 */
  lengthScale?: number;
}

/** Options for Matcha models. Applied only when modelType is 'matcha'. Kotlin OfflineTtsMatchaModelConfig. */
export interface TtsMatchaModelOptions {
  /** Noise scale (number >= 0). Default: 0.667 */
  noiseScale?: number;
  /** Length scale (number > 0). Default: 1.0 */
  lengthScale?: number;
}

/**
 * Options for Kokoro models. Applied only when modelType is 'kokoro'.
 * Kotlin OfflineTtsKokoroModelConfig. The language comes from the lexicon file
 * ({@link TtsAutoInitializeOptionsBase.lexiconLanguageId}) and, per synthesis, from
 * {@link TtsSynthesisOptions.lang}.
 */
export interface TtsKokoroModelOptions {
  /** Length scale (number > 0). If omitted, model default is used. */
  lengthScale?: number;
}

/** Options for KittenTTS models. Applied only when modelType is 'kitten'. Kotlin OfflineTtsKittenModelConfig. */
export interface TtsKittenModelOptions {
  /** Length scale (number > 0). If omitted, model default is used. */
  lengthScale?: number;
}

/** Options for Pocket TTS models. Applied only when modelType is 'pocket'. Kotlin has no init-time model config for pocket; reserved for future use. */
export interface TtsPocketModelOptions {
  // No init-time options in Kotlin OfflineTtsPocketModelConfig; voice cloning is via GenerationConfig at generate time.
}

/** Options for Supertonic models. Applied only when modelType is 'supertonic'. */
export interface TtsSupertonicModelOptions {
  // No init-time model options exposed by sherpa-onnx currently.
}

/**
 * Aggregate of per-model init/update blocks for the native bridge.
 * Prefer {@link TtsInitializeOptions} / {@link TtsUpdateOptions} discriminated unions in app code.
 */
export interface TtsModelOptions {
  vits?: TtsVitsModelOptions;
  matcha?: TtsMatchaModelOptions;
  kokoro?: TtsKokoroModelOptions;
  kitten?: TtsKittenModelOptions;
  pocket?: TtsPocketModelOptions;
  supertonic?: TtsSupertonicModelOptions;
}

/** Shared TTS init fields for auto and custom modes. */
export type TtsInitializeOptionsShared = {
  /**
   * Execution providers to try, in order (default `'cpu'`). A string is exactly one
   * attempt; a list is tried until one creates the engine. Nothing is added: there is no
   * implicit `'cpu'`. See `ProviderRequest` in `react-native-sherpa-onnx/provider`.
   */
  provider?: ProviderRequest;

  /**
   * Number of threads to use for inference.
   * More threads = faster processing but more CPU usage.
   * A value below 1 takes the default; Zipvoice always runs with 1 thread. Default: 2
   */
  numThreads?: number;

  /**
   * Enable debug logging from the TTS engine. Default: false
   */
  debug?: boolean;

  /**
   * Rule FST file(s) for TTS (OfflineTtsConfig.ruleFsts): one {@link FileSource} or a list.
   * Used for text normalization / ITN. A value that is not a FileSource rejects with
   * `TTS_INVALID_ARGUMENT`.
   */
  ruleFsts?: FileSource | readonly FileSource[];

  /**
   * Rule FAR file(s) for TTS (OfflineTtsConfig.ruleFars): one {@link FileSource} or a list.
   * Used for text normalization / ITN. A value that is not a FileSource rejects with
   * `TTS_INVALID_ARGUMENT`.
   */
  ruleFars?: FileSource | readonly FileSource[];

  /**
   * Max number of sentences per streaming callback (OfflineTtsConfig.maxNumSentences).
   * A value below 1 takes the default. Default: 1
   */
  maxNumSentences?: number;

  /**
   * Silence scale on config level (OfflineTtsConfig.silenceScale), a number from 0.01 to 10. Default: 0.2
   */
  silenceScale?: number;
};

/** Automatic model detection from a model directory (default). */
export type TtsAutoInitializeOptionsBase = TtsInitializeOptionsShared & {
  initMode?: 'auto';
  /**
   * Path to the model directory.
   * Can be an asset path, file system path, or auto-detection path.
   */
  modelSource: FileSource;

  /**
   * Quantization preference ('int8', 'fp16', etc.).
   */
  quantization?: QuantizationPreference;

  /**
   * Explicit lexicon file(s) for this model: a downloaded lexicon (see the download
   * module's `downloadLexicon` / `getLexiconPath`), a bundled asset or any other
   * {@link FileSource}. Works for every model, wherever its files come from. Pass a list
   * for `matcha`, `kokoro`, `kitten` and `zipvoice` (all are loaded); `vits` takes one;
   * `pocket` and `supertonic` have no lexicon (`TTS_INVALID_ARGUMENT`).
   *
   * When set it **replaces** the lexicon files found inside `modelSource` (they are not
   * loaded) and cannot be combined with `lexiconLanguageId`. A word that is in none of
   * the loaded lexicons is skipped. With `initMode: 'custom'` use `customConfig.lexicon`.
   * Changing it requires a new `createTts()`.
   */
  lexicon?: FileSource | FileSource[];

  /**
   * Which of the lexicon files shipped inside the model pack to load, from
   * `detectTtsModel().lexiconLanguages`. Ignored when {@link lexicon} is set (an error
   * if both are given).
   *
   * Supported model types: `vits`, `matcha`, `kokoro`, `kitten`, `zipvoice`. No-op for
   * `pocket` and `supertonic`. Changing this requires a new `createTts()` (engine re-init).
   *
   * Default: the first detected lexicon, except `zipvoice`, which loads all of them.
   * Auto-detect only sees `lexicon.txt` / `lexicon-*.txt` **inside** `modelSource`; a
   * lexicon from anywhere else goes through {@link lexicon}.
   *
   * Not the same as catalog `languages` hints or `synthesize({ lang })`.
   */
  lexiconLanguageId?: string;
};

type TtsCustomModelOptionsFor<T extends TtsConcreteModelType> = T extends 'vits'
  ? { modelOptions?: { vits: TtsVitsModelOptions } }
  : T extends 'matcha'
  ? { modelOptions?: { matcha: TtsMatchaModelOptions } }
  : T extends 'kokoro'
  ? { modelOptions?: { kokoro: TtsKokoroModelOptions } }
  : T extends 'kitten'
  ? { modelOptions?: { kitten: TtsKittenModelOptions } }
  : { modelOptions?: never };

/** Explicit per-file paths; skips native auto-detection. */
export type TtsCustomInitializeOptions<
  T extends TtsConcreteModelType = TtsConcreteModelType
> = TtsInitializeOptionsShared & {
  initMode: 'custom';
  modelType: T;
  customConfig: import('./customConfig').TtsCustomConfigByModelType[T];
} & TtsCustomModelOptionsFor<T>;

/** `modelType` omitted or `'auto'`: no `modelOptions` (set an explicit `modelType` to pass scales). */
export type TtsInitializeOptionsAuto = TtsAutoInitializeOptionsBase & {
  modelType?: 'auto' | undefined;
  modelOptions?: never;
};

export type TtsInitializeOptionsVits = TtsAutoInitializeOptionsBase & {
  modelType: 'vits';
  modelOptions?: { vits: TtsVitsModelOptions };
  /** VITS loads a single lexicon file. */
  lexicon?: FileSource;
};

export type TtsInitializeOptionsMatcha = TtsAutoInitializeOptionsBase & {
  modelType: 'matcha';
  modelOptions?: { matcha: TtsMatchaModelOptions };
};

export type TtsInitializeOptionsKokoro = TtsAutoInitializeOptionsBase & {
  modelType: 'kokoro';
  modelOptions?: { kokoro: TtsKokoroModelOptions };
};

export type TtsInitializeOptionsKitten = TtsAutoInitializeOptionsBase & {
  modelType: 'kitten';
  modelOptions?: { kitten: TtsKittenModelOptions };
};

export type TtsInitializeOptionsPocket = TtsAutoInitializeOptionsBase & {
  modelType: 'pocket';
  modelOptions?: never;
  lexicon?: never;
};

export type TtsInitializeOptionsZipvoice = TtsAutoInitializeOptionsBase & {
  modelType: 'zipvoice';
  modelOptions?: never;
};

export type TtsInitializeOptionsSupertonic = TtsAutoInitializeOptionsBase & {
  modelType: 'supertonic';
  modelOptions?: never;
  lexicon?: never;
};

export type TtsAutoInitializeOptions =
  | TtsInitializeOptionsAuto
  | TtsInitializeOptionsVits
  | TtsInitializeOptionsMatcha
  | TtsInitializeOptionsKokoro
  | TtsInitializeOptionsKitten
  | TtsInitializeOptionsPocket
  | TtsInitializeOptionsZipvoice
  | TtsInitializeOptionsSupertonic;

/**
 * Configuration for TTS initialization. Discriminated by `initMode` and `modelType`:
 * auto mode scans a model directory; custom mode supplies explicit {@link FileSource} paths.
 */
export type TtsInitializeOptions =
  | TtsAutoInitializeOptions
  | TtsCustomInitializeOptions;

/** No runtime parameter change. */
export type TtsUpdateOptionsEmpty = {
  modelType?: never;
  modelOptions?: never;
};

export type TtsUpdateOptionsAuto = {
  modelType?: 'auto';
  modelOptions?: never;
};

export type TtsUpdateOptionsVits = {
  modelType: 'vits';
  modelOptions?: { vits: TtsVitsModelOptions };
};

export type TtsUpdateOptionsMatcha = {
  modelType: 'matcha';
  modelOptions?: { matcha: TtsMatchaModelOptions };
};

export type TtsUpdateOptionsKokoro = {
  modelType: 'kokoro';
  modelOptions?: { kokoro: TtsKokoroModelOptions };
};

export type TtsUpdateOptionsKitten = {
  modelType: 'kitten';
  modelOptions?: { kitten: TtsKittenModelOptions };
};

export type TtsUpdateOptionsPocket = {
  modelType: 'pocket';
  modelOptions?: never;
};

export type TtsUpdateOptionsZipvoice = {
  modelType: 'zipvoice';
  modelOptions?: never;
};

export type TtsUpdateOptionsSupertonic = {
  modelType: 'supertonic';
  modelOptions?: never;
};

/**
 * Options for updating TTS model parameters at runtime.
 * Only the block matching `modelType` is applied. Use `{}` for a no-op update.
 */
export type TtsUpdateOptions =
  | TtsUpdateOptionsEmpty
  | TtsUpdateOptionsAuto
  | TtsUpdateOptionsVits
  | TtsUpdateOptionsMatcha
  | TtsUpdateOptionsKokoro
  | TtsUpdateOptionsKitten
  | TtsUpdateOptionsPocket
  | TtsUpdateOptionsZipvoice
  | TtsUpdateOptionsSupertonic;

export type SubtitleMode = 'off' | 'proportional' | 'estimated' | 'accurate';
export type SubtitleGranularity = 'sentence' | 'word' | 'character';

/** Zipvoice cloning: reference audio from OfflineAudioBuffer; prompt text required. */
export type TtsVoiceCloneZipvoice = {
  kind: 'zipvoice';
  referenceAudio: OfflineAudioBufferRef | OfflineBufferHandle;
  referenceText: string;
};

/** Pocket cloning: reference audio from OfflineAudioBuffer; transcript optional. */
export type TtsVoiceClonePocket = {
  kind: 'pocket';
  referenceAudio: OfflineAudioBufferRef | OfflineBufferHandle;
  referenceText?: string;
};

export type TtsVoiceClone = TtsVoiceCloneZipvoice | TtsVoiceClonePocket;

/**
 * Pre-phonemized generate input. Exclusive: set one of these, not both.
 * Runtime does not reject both — upstream yields empty audio / `TTS_GENERATE_FAILED`.
 *
 * These are **not** the init-time `tokens.txt` / `customConfig.tokens` vocabulary file.
 */
export type TtsPhonemeInput =
  | {
      /**
       * Unicode codepoints of phonemes (`ch.codePointAt(0)`), one inner array per sentence.
       * Not `tokens.txt` IDs. Honored for vits / matcha / kokoro / kitten. ZipVoice ignores this.
       */
      phonemeCodepoints: number[][];
      tokens?: never;
    }
  | {
      /**
       * Phoneme strings for ZipVoice (and pinyin-like frontends), one inner array per sentence.
       * Not the init-time `tokens.txt` path.
       */
      tokens: string[][];
      phonemeCodepoints?: never;
    };

/**
 * Deterministic offline TTS progress for {@link TtsSynthesisOptions.onProgress}.
 *
 * Composition (always):
 * `fraction = (segmentIndex + clamp01(generateFraction)) / segmentCount`
 *
 * - `segmentation.mode === 'off'`: `segmentCount === 1`, so `fraction === generateFraction`.
 * - `segmentation.mode === 'auto'`: segment `i` owns bar slice `[i/N, (i+1)/N]`;
 *   Sherpa batch/`maxNumSentences` progress fills the slice.
 *
 * Sherpa `generateFraction` is batch/sentence based (not sample-exact). Short
 * one-batch segments often jump `0 → 1` within the slice.
 */
export type TtsSynthesisProgress = {
  /** Overall 0..1 for a single progress bar (monotonic). */
  fraction: number;
  /** 0-based index of the segment currently synthesizing. */
  segmentIndex: number;
  segmentCount: number;
  /** Sherpa generate progress within the current segment, 0..1. */
  generateFraction: number;
  elapsedMs: number;
};

/**
 * Options for buffer-to-buffer TTS synthesis via `tts.synthesize()`.
 * No subtitle/alignment options — those are separate modules.
 *
 * **Language:** `lang` is forwarded as `GenerationConfig.extra["lang"]` when the native batch path
 * uses `generateWithConfig`. Upstream **honors** it only for `kokoro` and `supertonic`. For `vits`,
 * `matcha`, and `kitten` it is ignored.
 * For `zipvoice` / `pocket`, use `voiceClone` and model-specific `extra` keys — not `lang`.
 * Use {@link supportsSynthesisLang} from `./languagePolicy` before UI promises.
 *
 * `lang` does **not** switch the lexicon file loaded at init; use `lexiconLanguageId` + re-init.
 *
 * `numSteps` (`GenerationConfig.numSteps`): honored for **supertonic** (no `voiceClone`),
 * **zipvoice**, and **pocket**. Zipvoice/Pocket require `voiceClone` when `numSteps` is set.
 * Setting it on vits / matcha / kokoro / kitten throws `TTS_NUM_STEPS_UNSUPPORTED`.
 * Omit to keep the upstream default. See {@link supportsNumSteps} / {@link requiresVoiceCloneForNumSteps}.
 * `silenceScale` applies on every path (a number from 0.01 to 10; without it the init level of the engine applies).
 * Ranges: `speed` > 0, `silenceScale` 0.01 to 10, `numSteps` >= 1; a value outside rejects with `TTS_INVALID_ARGUMENT`.
 *
 * **Phonemes:** Prefer a lexicon at init + raw text. `phonemeCodepoints` / `tokens` are
 * a power-user escape hatch (empty text buffer is ignored when they are set).
 */
export type TtsSynthesisOptions = {
  sid?: number;
  speed?: number;
  silenceScale?: number;
  numSteps?: number;
  /**
   * Runtime language hint. Prefer this over `extra.lang` (same native key; this wins on conflict).
   *
   * **Effective:** `kokoro`, `supertonic` (upstream: `en`, `ko`, `es`, `pt`, `fr`).
   * **Ignored (no-op):** `vits`, `matcha`, `kitten` — passing `lang` does not change output language.
   * **Not applicable:** `zipvoice`, `pocket` (voice-clone models).
   */
  lang?: string;
  /**
   * Additional generation extras (`GenerationConfig.extra`, e.g. Pocket `temperature`).
   * Numbers and booleans are sent as strings; other value types throw `TTS_INVALID_ARGUMENT`.
   * For `lang`, prefer the `lang` property above.
   */
  extra?: Record<string, string | number | boolean>;
  voiceClone?: TtsVoiceClone;
  segmentation?: {
    mode?: 'off' | 'manual' | 'auto';
    policy?: SegmentationPolicy;
  };
  errorRecovery?: ErrorRecoveryStrategy;
  maxRetriesPerSegment?: number;
  retryExhaustedFallback?: RetryExhaustedFallback;
  /**
   * Offline synthesis progress (`segmentation.mode` `'off'` or `'auto'`).
   * See {@link TtsSynthesisProgress} for the composition formula.
   */
  onProgress?: (progress: TtsSynthesisProgress) => void;
  overlapChars?: number;
  textSkipPlaceholder?: string;
  linkMap?: SegmentLinkMapRef;
  /**
   * Stops the call. Checked before the call and before each segment and retry; a
   * segment that is already running in native code stops at the model's next chunk
   * (a sentence or a group of words, depending on the model). On abort the promise
   * rejects with `code: 'TTS_CANCELLED'` (`name: 'AbortError'`) and
   * `audioOut` stays empty.
   */
  signal?: AbortSignal;
  /**
   * Also return a {@link TtsTimeline}: where each text segment landed in the
   * output audio. Use it to follow along (e.g. highlight the sentence being
   * spoken). Default false.
   */
  timeline?: boolean;
} & Partial<TtsPhonemeInput>;

/** One synthesized text segment in the output audio. */
export interface TtsTimelineSegment {
  /** UTF-16 range of the segment in the input text buffer. */
  utf16Start: number;
  utf16End: number;
  /** First sample of the segment in the output buffer. */
  startSample: number;
  numSamples: number;
  /** The segment failed and was replaced by a short silence (`errorRecovery: 'skip'`). */
  skipped: boolean;
}

/**
 * Text ↔ audio map of one `synthesize` call. With `segmentation.mode: 'off'`
 * it has a single segment for the whole text.
 */
export interface TtsTimeline {
  sampleRate: number;
  /**
   * False when the audio text differs from the buffer text (`overlapChars > 0`
   * or a policy that rewrites text, e.g. `text_punctuation_assisted`): ranges
   * are then approximate.
   */
  exact: boolean;
  segments: TtsTimelineSegment[];
}

export interface TtsSynthesisResult {
  status: 'complete' | 'partial' | 'failed';
  totalSegments: number;
  completedSegments: number;
  skippedSegments: SkippedSegmentInfo[];
  failedSegment?: FailedSegmentInfo;
  processingTimeMs: number;
  linkMap?: SegmentLinkMapRef;
  /** Present when `options.timeline` was true. */
  timeline?: TtsTimeline;
}

/**
 * Options for the live offline TTS pipeline overload.
 * Extends `LiveOfflinePipelineBaseOptions` which requires `segmentation.policy`
 * with a text-domain evaluator (e.g. `text_synthetic_auto`).
 *
 * See: docs/migration/liveOverload/sub-05-tts-live-overload.md
 * See: docs/migration/liveOverload/offline-stt-live-pipeline-mandatory-segmentation.md
 */
export type TtsLivePipelineOptions = LiveOfflinePipelineBaseOptions & {
  /** Speaker ID for the entire pipeline. Default 0. Overridable per-segment via `segment.meta.sid`. */
  sid?: number;
  /** Speed multiplier. Default 1.0. Overridable per-segment via `segment.meta.speed`. */
  speed?: number;
  /**
   * Runtime language override (`extra["lang"]`). Effective for kokoro and supertonic only.
   * Applied to every segment in the pipeline.
   */
  lang?: string;
  /**
   * Flow-/diffusion steps (`GenerationConfig.numSteps`). Live-only subset of
   * {@link TtsSynthesisOptions.numSteps}: **supertonic** without `voiceClone`, or
   * **pocket** with `voiceClone`. Zipvoice + `numSteps`/`voiceClone` is batch-only —
   * native live pipelines reject Zipvoice cloning on Android and iOS.
   */
  numSteps?: number;
  /** Silence scale (a number from 0.01 to 10); without it the init level of the engine applies. */
  silenceScale?: number;
  /**
   * Voice cloning configuration. Initialized once per pipeline.
   * Applies to all segments (cloning reference is loaded at pipeline start, not per segment).
   * Live: **Pocket** only. Zipvoice cloning is supported on batch `synthesize`, not live.
   */
  voiceClone?: TtsVoiceClone;
  /**
   * Optional mirror of every committed audio segment that lands on the output `LiveAudioBuffer`.
   * Same constraints as STT's `onSegment` (worker thread, no `onPartial`).
   */
  onSegment?: (segment: SpeechSegment) => void;
} & Partial<TtsPhonemeInput>;

/**
 * Instance-based batch TTS engine returned by createTts().
 * Use synthesize() for buffer-to-buffer offline synthesis.
 * For live pipelines, use the LiveText/LiveAudio synthesize overload.
 * Call destroy() when done to free native resources.
 */
export interface TtsEngine {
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
   * Whether the engine can turn plain text into tokens: a lexicon is loaded (option
   * `lexicon` or one found in the model folder), or the engine is Pocket / Supertonic, or
   * it is a VITS model whose metadata says `frontend = "characters"`. When `false`,
   * `synthesize` rejects text with `TTS_LEXICON_MISSING`, while `tokens` /
   * `phonemeCodepoints` input still works. `true` does not mean the lexicon matches the
   * language of the text. Init never fails because of it.
   */
  readonly acceptsText: boolean;
  /**
   * Buffer-to-buffer offline TTS synthesis.
   * Reads text from an OfflineTextBuffer and writes audio into an empty OfflineAudioBuffer.
   *
   * @param textIn - Offline text buffer (input text source)
   * @param audioOut - Empty offline audio buffer (output target); sampleRate must match model output rate
   * @param options - Synthesis options (sid, speed, voiceClone, etc.)
   * @throws {Error} `TTS_INVALID_ARGUMENT` — live/offline overload mismatch or bad buffers.
   * @throws {Error} `TTS_NUM_STEPS_UNSUPPORTED` — `numSteps` set on an unsupported model type.
   * @throws {Error} `TTS_NUM_STEPS_REQUIRES_VOICE_CLONE` — zipvoice/pocket `numSteps` without reference audio.
   * @throws {Error} `TTS_GENERATE_FAILED` — native synthesis failed.
   * @throws {Error} `TTS_LEXICON_MISSING` — plain text was given while `acceptsText` is `false` (no `tokens` / `phonemeCodepoints`).
   * @throws {Error} `TTS_BUFFER_NOT_FOUND` — input text, output audio or reference audio buffer is unknown.
   * @throws {Error} `TTS_BUFFER_KIND_MISMATCH` — a buffer id is of the wrong kind (e.g. a live buffer where an offline one is required).
   * @throws {Error} `TTS_BUFFER_EMPTY` — the input text buffer holds no text.
   * @throws {Error} `TTS_SAMPLE_RATE_MISMATCH` — the output audio buffer's sample rate differs from the model's output rate.
   * @throws {Error} `TTS_AUDIO_OUT_ALREADY_POPULATED` — the output audio buffer already holds samples.
   * @throws {Error} `TTS_CANCELLED` — `options.signal` aborted before the call, a segment or a retry started, or the instance was destroyed or re-created during the run (`name: 'AbortError'`).
   */
  synthesize(
    textIn: OfflineTextBufferRef | OfflineTextBufferHandle,
    audioOut: OfflineAudioBufferRef | OfflineBufferHandle,
    options?: TtsSynthesisOptions
  ): Promise<TtsSynthesisResult>;
  /**
   * Live offline TTS pipeline: reads committed text segments from a `LiveTextBuffer`,
   * synthesizes each via the offline TTS engine, and writes audio chunks to a `LiveAudioBuffer`.
   * Segmentation policy is mandatory (text domain).
   *
   * See: docs/migration/liveOverload/sub-05-tts-live-overload.md
   *
   * @param textIn - Live text buffer (recording state, text domain segmentation applied)
   * @param audioOut - Live audio buffer (recording state, sampleRate must equal model sampleRate)
   * @param options - Pipeline options including mandatory segmentation policy
   * @returns Handle to control and inspect the running pipeline
   * @throws {Error} `TTS_INVALID_ARGUMENT` — live/offline overload mismatch or missing segmentation.
   * @throws {Error} `TTS_LEXICON_MISSING` — the model has no text frontend (`acceptsText` is false) and no `tokens` / `phonemeCodepoints` were given.
   * @throws {Error} `PIPELINE_OFFLINE_SEGMENTATION_REQUIRED` — live path requires a segmentation policy, `attachedSegmentationEngineId` or `segmentLiveBufferId`.
   * @throws {Error} `TTS_BUFFER_NOT_FOUND` — a live text, audio or segment buffer id is unknown or released.
   * @throws {Error} `TTS_BUFFER_KIND_MISMATCH` — a buffer is not the required kind.
   * @throws {Error} `TTS_BUFFER_NOT_RECORDING` — the live text input or live audio output is not recording.
   * @throws {Error} `TTS_SAMPLE_RATE_MISMATCH` — the audio output sample rate differs from the model rate.
   * @throws {Error} `TTS_PIPELINE_ALREADY_RUNNING` — this instance already runs a live pipeline.
   * @throws {Error} `TTS_INSTANCE_NOT_FOUND` — the engine was destroyed, its re-init failed, or it has no sample rate.
   * @throws {Error} `TTS_INTERNAL_ERROR` — the segmentation engine gave no segment buffer for a speech-domain policy.
   * @throws {Error} `AUDIO_BUFFER_INVALIDATED` — a live audio buffer was moved into an offline buffer before the pipeline started.
   * @throws {Error} `SEGMENTATION_BUFFER_NOT_RECORDING` — with `segmentation.mode: 'auto'`, the live input is already finalized when the segmentation engine attaches.
   */
  synthesize(
    textIn: LiveTextBufferIdSource,
    audioOut: LiveAudioBufferIdSource,
    options: TtsLivePipelineOptions
  ): Promise<TtsPipelineHandle>;
  /**
   * Update runtime synthesis params.
   * Never stops a live pipeline: while one runs on the instance it rejects at once with `TTS_INSTANCE_BUSY`.
   * @throws {Error} `TTS_INVALID_ARGUMENT` — a noise scale that is negative or not finite, or a length scale that is not finite or <= 0.
   * @throws {Error} `TTS_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
   * @throws {Error} `TTS_INIT_FAILED` — the model did not load again (the instance has no engine until the next create).
   * @throws {Error} `TTS_INSTANCE_BUSY` — a live pipeline runs on the instance, another init of it runs, or a synthesis did not end within 10 s.
   */
  updateParams(options: TtsUpdateOptions): Promise<{
    success: boolean;
    detectedModels: DetectedModelEntry[];
  }>;
  getModelInfo(): Promise<TtsModelInfo>;
  /**
   * Model output sample rate.
   * @throws {Error} `TTS_QUERY_FAILED` — native query failed.
   * @throws {Error} `TTS_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
   */
  getSampleRate(): Promise<number>;
  /**
   * Number of speakers in the loaded model.
   * @throws {Error} `TTS_QUERY_FAILED` — native query failed.
   * @throws {Error} `TTS_INSTANCE_NOT_FOUND` — no usable engine for this instance (destroyed, or its re-init failed).
   */
  getNumSpeakers(): Promise<number>;
  destroy(): Promise<void>;
}

/**
 * Information about TTS model capabilities.
 */
export interface TtsModelInfo {
  /**
   * Sample rate that the model generates audio at.
   */
  sampleRate: number;

  /**
   * Number of speakers/voices available in the model.
   * - 0 or 1: Single-speaker model
   * - >1: Multi-speaker model
   */
  numSpeakers: number;
}

/** Save TTS audio to an absolute file path (include extension matching `format`, e.g. `.wav`, `.mp3`). */
export type SaveAudioTargetFile = { kind: 'file'; path: string };

/**
 * Save TTS audio via Android Storage Access Framework into a user-granted directory tree.
 * **Android only** — throws on other platforms.
 */
export type SaveAudioTargetAndroidContent = {
  kind: 'androidContent';
  directoryUri: string;
  filename: string;
};

export type SaveAudioTarget =
  | SaveAudioTargetFile
  | SaveAudioTargetAndroidContent;
