/**
 * The argument SHAPE of every init bridge options object that feeds a typed codegen struct: the
 * primitive type of each key (a type check only, never a value rule: ranges and defaults are the
 * shared C++ resolve). iOS codegen drops a value of the wrong type without a trace (a string for
 * `numThreads` arrives as "not set"), so the TypeScript builders check it before the call and
 * reject with `<MODULE>_INVALID_ARGUMENT` naming the key. The tables mirror the
 * `*InitBridgeOptions` types of `NativeSherpaOnnx.ts` (guarded by jest: a key added there needs a
 * row here). `object` is a non-null, non-array object (`Object` in the spec).
 */
import { sdkError } from '../sdkError';

export type InitShapeKind = 'string' | 'number' | 'boolean' | 'object';
export type InitShape = Readonly<Record<string, InitShapeKind>>;

export const STT_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  debug: 'boolean',
  hotwordsFile: 'string',
  hotwordsScore: 'number',
  numThreads: 'number',
  provider: 'string',
  ruleFsts: 'string',
  ruleFars: 'string',
  dither: 'number',
  modelOptions: 'object',
  modelingUnit: 'string',
  bpeVocab: 'string',
};

export const STREAMING_STT_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  enableEndpoint: 'boolean',
  decodingMethod: 'string',
  maxActivePaths: 'number',
  hotwordsFile: 'string',
  hotwordsScore: 'number',
  modelingUnit: 'string',
  bpeVocab: 'string',
  numThreads: 'number',
  provider: 'string',
  ruleFsts: 'string',
  ruleFars: 'string',
  dither: 'number',
  blankPenalty: 'number',
  debug: 'boolean',
  rule1MustContainNonSilence: 'boolean',
  rule1MinTrailingSilenceMs: 'number',
  rule1MinUtteranceLengthMs: 'number',
  rule2MustContainNonSilence: 'boolean',
  rule2MinTrailingSilenceMs: 'number',
  rule2MinUtteranceLengthMs: 'number',
  rule3MustContainNonSilence: 'boolean',
  rule3MinTrailingSilenceMs: 'number',
  rule3MinUtteranceLengthMs: 'number',
};

export const TTS_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  numThreads: 'number',
  debug: 'boolean',
  noiseScale: 'number',
  noiseScaleW: 'number',
  lengthScale: 'number',
  ruleFsts: 'string',
  ruleFars: 'string',
  maxNumSentences: 'number',
  silenceScale: 'number',
  provider: 'string',
  lexiconLanguageId: 'string',
  lexicon: 'string',
};

export const VAD_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
  sampleRate: 'number',
  scoreThreshold: 'number',
  minSpeechDurationMs: 'number',
  minSilenceDurationMs: 'number',
  maxSpeechDurationMs: 'number',
  windowSize: 'number',
};

export const ENHANCEMENT_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
};

export const SEPARATION_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
};

export const SPEAKER_EMBEDDING_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
};

export const DIARIZATION_INIT_SHAPE: InitShape = {
  segmentationModel: 'string',
  embeddingModel: 'string',
  windowShiftRatio: 'number',
  numClusters: 'number',
  threshold: 'number',
  computeConfidence: 'boolean',
  minDurationOnMs: 'number',
  minDurationOffMs: 'number',
  minActiveRatio: 'number',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
};

export const LANGUAGE_ID_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  tailPaddings: 'number',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
};

export const AUDIO_TAGGING_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  topK: 'number',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
};

export const KWS_INIT_SHAPE: InitShape = {
  encoder: 'string',
  decoder: 'string',
  joiner: 'string',
  tokens: 'string',
  keywords: 'string',
  keywordsScore: 'number',
  keywordsThreshold: 'number',
  numTrailingBlanks: 'number',
  maxActivePaths: 'number',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
};

export const PUNCTUATION_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  quantization: 'string',
  modelType: 'string',
  numThreads: 'number',
  provider: 'string',
  debug: 'boolean',
};

export const OCR_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  modelType: 'string',
  numThreads: 'number',
  provider: 'string',
  maxSideLen: 'number',
  enableOrientationClassifier: 'boolean',
  detBoxThresh: 'number',
  detBoxScoreThresh: 'number',
  detUnclipRatio: 'number',
  maxNewTokens: 'number',
  maxPixels: 'number',
  quantization: 'string',
};

export const ALIGNMENT_INIT_SHAPE: InitShape = {
  initMode: 'string',
  modelDir: 'string',
  modelPaths: 'object',
  modelType: 'string',
  quantization: 'string',
  numThreads: 'number',
  provider: 'string',
};

/**
 * Rejects an options object whose value has another primitive type than its shape row names
 * (`undefined` and `null` count as not set; a key without a row is left to the native resolve).
 * Returns `options` so a builder can `return assertInitBridgeShape(...)`.
 */
export function assertInitBridgeShape<T extends object>(
  options: T,
  shape: InitShape,
  code: string,
  label: string
): T {
  for (const [key, value] of Object.entries(options)) {
    if (value === undefined || value === null) continue;
    const kind = shape[key];
    if (kind === undefined) continue;
    const actual = Array.isArray(value) ? 'array' : typeof value;
    if (actual !== kind) {
      throw sdkError(
        code,
        `${label}: option '${key}' must be ${
          kind === 'object' ? 'an object' : `a ${kind}`
        } (got ${actual})`
      );
    }
  }
  return options;
}
