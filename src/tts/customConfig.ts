import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  createInvalidArgumentError,
  isFileSource,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import { resolveFileSource } from '../detect/resolveModelInput';
import type { TtsConcreteModelType, TtsModelType } from './types';

export const TtsErrorCode = {
  /** A method was called after `destroy()`. */
  DESTROYED: 'TTS_DESTROYED',
  INVALID_ARGUMENT: 'TTS_INVALID_ARGUMENT',
  BUFFER_NOT_FOUND: 'TTS_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'TTS_BUFFER_KIND_MISMATCH',
  BUFFER_EMPTY: 'TTS_BUFFER_EMPTY',
  BUFFER_NOT_RECORDING: 'TTS_BUFFER_NOT_RECORDING',
  SAMPLE_RATE_MISMATCH: 'TTS_SAMPLE_RATE_MISMATCH',
  /** A pipeline start while a pipeline of this engine still runs (one stream per engine). */
  PIPELINE_ALREADY_RUNNING: 'TTS_PIPELINE_ALREADY_RUNNING',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'TTS_PROVIDER_FAILED',
  /**
   * The create call failed and its last attempt was `cpu` (or it failed before any attempt):
   * the model is the problem, not the provider. `error.userInfo.attempts` lists the attempts
   * made (empty when the call failed before the first one).
   */
  INIT_FAILED: 'TTS_INIT_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'TTS_OUT_OF_MEMORY',
  /**
   * No usable engine for this instance id: it was never created, destroyed, or its re-create
   * failed (the old engine is released before the new one loads). A create works again.
   */
  INSTANCE_NOT_FOUND: 'TTS_INSTANCE_NOT_FOUND',
  /**
   * Another create of the id runs, a use of its engine (a synthesis) or the release of a destroyed
   * instance's engine did not end within 10 s, or `updateParams` was called while a live pipeline
   * runs on the id (an update never stops it). The engine is left as it was. A destroy is never busy:
   * it resolves at once and the engine is freed when its last use ends.
   */
  INSTANCE_BUSY: 'TTS_INSTANCE_BUSY',
  AUDIO_OUT_ALREADY_POPULATED: 'TTS_AUDIO_OUT_ALREADY_POPULATED',
  CANCELLED: 'TTS_CANCELLED',
  DESTROY_FAILED: 'TTS_DESTROY_FAILED',
  DETECT_FAILED: 'TTS_DETECT_FAILED',
  EMPTY_OUTPUT: 'TTS_EMPTY_OUTPUT',
  GENERATE_FAILED: 'TTS_GENERATE_FAILED',
  INTERNAL_ERROR: 'TTS_INTERNAL_ERROR',
  LEXICON_MISSING: 'TTS_LEXICON_MISSING',
  NUM_STEPS_REQUIRES_VOICE_CLONE: 'TTS_NUM_STEPS_REQUIRES_VOICE_CLONE',
  NUM_STEPS_UNSUPPORTED: 'TTS_NUM_STEPS_UNSUPPORTED',
  OFFLINE_LIVE_PIPELINE_FAILED: 'TTS_OFFLINE_LIVE_PIPELINE_FAILED',
  PIPELINE_VOICE_CLONE_REF_NOT_FOUND: 'TTS_PIPELINE_VOICE_CLONE_REF_NOT_FOUND',
  PIPELINE_VOICE_CLONE_UNSUPPORTED: 'TTS_PIPELINE_VOICE_CLONE_UNSUPPORTED',
  QUERY_FAILED: 'TTS_QUERY_FAILED',
} as const;

export type TtsErrorCode = (typeof TtsErrorCode)[keyof typeof TtsErrorCode];

export type TtsCustomPathKey =
  | 'ttsModel'
  | 'tokens'
  | 'lexicon'
  | 'voices'
  | 'acousticModel'
  | 'vocoder'
  | 'encoder'
  | 'decoder'
  | 'lmFlow'
  | 'lmMain'
  | 'textConditioner'
  | 'vocabJson'
  | 'tokenScoresJson'
  | 'durationPredictor'
  | 'textEncoder'
  | 'vectorEstimator'
  | 'ttsJson'
  | 'unicodeIndexer'
  | 'voiceStyle';

export interface TtsVitsCustomConfig {
  ttsModel: FileSource;
  tokens: FileSource;
  lexicon?: FileSource;
}

export interface TtsMatchaCustomConfig {
  acousticModel: FileSource;
  vocoder: FileSource;
  tokens: FileSource;
  /** One lexicon or several (all are loaded). */
  lexicon?: FileSource | FileSource[];
}

export interface TtsKokoroCustomConfig {
  ttsModel: FileSource;
  tokens: FileSource;
  voices: FileSource;
  /** One lexicon or several (all are loaded). */
  lexicon?: FileSource | FileSource[];
}

export interface TtsKittenCustomConfig {
  ttsModel: FileSource;
  tokens: FileSource;
  voices: FileSource;
  /** One lexicon or several (all are loaded). */
  lexicon?: FileSource | FileSource[];
}

export interface TtsPocketCustomConfig {
  lmFlow: FileSource;
  lmMain: FileSource;
  encoder: FileSource;
  decoder: FileSource;
  textConditioner: FileSource;
  vocabJson: FileSource;
  tokenScoresJson: FileSource;
}

export interface TtsZipvoiceCustomConfig {
  encoder: FileSource;
  decoder: FileSource;
  vocoder: FileSource;
  tokens: FileSource;
  /**
   * One lexicon or several (all are loaded). ZipVoice skips every word missing
   * from the loaded lexicons, so English text with the zh-en model needs an
   * English lexicon next to the Chinese one, e.g. `[lexiconZh, lexiconEnUs]`.
   */
  lexicon?: FileSource | FileSource[];
}

export interface TtsSupertonicCustomConfig {
  durationPredictor: FileSource;
  textEncoder: FileSource;
  vectorEstimator: FileSource;
  vocoder: FileSource;
  ttsJson: FileSource;
  unicodeIndexer: FileSource;
  voiceStyle: FileSource;
}

export type TtsCustomConfigByModelType = {
  vits: TtsVitsCustomConfig;
  matcha: TtsMatchaCustomConfig;
  kokoro: TtsKokoroCustomConfig;
  kitten: TtsKittenCustomConfig;
  pocket: TtsPocketCustomConfig;
  zipvoice: TtsZipvoiceCustomConfig;
  supertonic: TtsSupertonicCustomConfig;
};

export type TtsCustomConfig = TtsCustomConfigByModelType[TtsConcreteModelType];

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `TTS_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertTtsCustomConfig(
  customConfig: Record<string, unknown>
): void {
  const { lexicon, ...rest } = customConfig;
  if (Array.isArray(lexicon)) {
    assertLexiconList(lexicon);
    assertCustomModelConfig(rest, TtsErrorCode.INVALID_ARGUMENT);
    return;
  }
  assertCustomModelConfig(customConfig, TtsErrorCode.INVALID_ARGUMENT);
}

function assertLexiconList(lexicon: unknown[]): void {
  if (lexicon.length === 0 || !lexicon.every(isFileSource)) {
    createInvalidArgumentError(
      TtsErrorCode.INVALID_ARGUMENT,
      'customConfig.lexicon must be a FileSource or a non-empty array of FileSource objects'
    );
  }
}

/** Model types whose engine reads several lexicon files (`matcha`, `kokoro`, `kitten`, `zipvoice`). */
const MULTI_LEXICON_TYPES: ReadonlySet<string> = new Set([
  'matcha',
  'kokoro',
  'kitten',
  'zipvoice',
]);

/**
 * Resolves a lexicon option (one `FileSource` or a list) to the native form: absolute
 * paths joined with ',' (the multi-lexicon form upstream reads). Used for the init option
 * `lexicon` and for `customConfig.lexicon`.
 *
 * @param modelType Model type when known; `'auto'` / `undefined` leaves the check to native init.
 * @throws {Error} `TTS_INVALID_ARGUMENT` — a list on a single-lexicon model type
 * (`vits`), any lexicon on `pocket` / `supertonic`, an empty list, a value that is not a
 * FileSource, or a path that contains ','.
 */
export async function resolveTtsLexiconSources(
  modelType: TtsModelType | undefined,
  lexicon: FileSource | FileSource[]
): Promise<string> {
  const sources = Array.isArray(lexicon) ? lexicon : [lexicon];
  if (Array.isArray(lexicon)) {
    assertLexiconList(lexicon);
  } else if (!isFileSource(lexicon)) {
    createInvalidArgumentError(
      TtsErrorCode.INVALID_ARGUMENT,
      'lexicon must be a FileSource or a non-empty array of FileSource objects'
    );
  }
  if (modelType === 'pocket' || modelType === 'supertonic') {
    createInvalidArgumentError(
      TtsErrorCode.INVALID_ARGUMENT,
      `lexicon is not supported for TTS modelType '${modelType}'`
    );
  }
  if (
    sources.length > 1 &&
    modelType !== undefined &&
    modelType !== 'auto' &&
    !MULTI_LEXICON_TYPES.has(modelType)
  ) {
    createInvalidArgumentError(
      TtsErrorCode.INVALID_ARGUMENT,
      `lexicon as an array is only supported for ${[
        ...MULTI_LEXICON_TYPES,
      ].join(', ')}, not '${modelType}'`
    );
  }
  const resolved = await Promise.all(
    sources.map(async (source) => {
      const paths = await resolveFileSource({ lexicon: source }, 'files');
      return paths.lexicon;
    })
  );
  for (const path of resolved) {
    if (!path || path.includes(',')) {
      createInvalidArgumentError(
        TtsErrorCode.INVALID_ARGUMENT,
        `lexicon path must be set and must not contain ',': ${path}`
      );
    }
  }
  return resolved.join(',');
}

/**
 * Resolves `customConfig` to native paths. A `lexicon` array is resolved per entry and
 * joined with ',' — the multi-lexicon form upstream reads.
 *
 * @throws {Error} `TTS_INVALID_ARGUMENT` — invalid or unknown keys, a lexicon array on
 * a single-lexicon model type, or a lexicon path that contains ','.
 */
export async function resolveTtsCustomConfigPaths(
  modelType: TtsConcreteModelType,
  customConfig: TtsCustomConfig
): Promise<Record<string, string>> {
  const { lexicon, ...rest } = customConfig as unknown as Record<
    string,
    unknown
  >;
  if (!Array.isArray(lexicon)) {
    return resolveCustomPaths(modelType, customConfig);
  }
  assertLexiconList(lexicon);
  const joined = await resolveTtsLexiconSources(
    modelType,
    lexicon as FileSource[]
  );
  const paths = await resolveCustomPaths(modelType, {
    ...rest,
    lexicon: (lexicon as FileSource[])[0],
  } as unknown as TtsCustomConfig);
  return { ...paths, lexicon: joined };
}

function resolveCustomPaths(
  modelType: TtsConcreteModelType,
  customConfig: TtsCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Tts,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: TtsErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for TTS modelType '${mt}'`,
  });
}
