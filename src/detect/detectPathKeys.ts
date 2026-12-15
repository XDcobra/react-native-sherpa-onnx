/**
 * The one TypeScript list of the path keys of each detect category. Each array mirrors the
 * `PATH_TABLE` row of the same category in android/src/main/cpp/jni/model_detect/common/
 * sherpa-onnx-model-path-fill.cpp, key for key and in the same order; the jest guard
 * `detectPathKeysGuard.test.ts` fails when the two differ. The public `*DetectPaths` types are
 * derived from the arrays and every detect facade picks its paths through {@link pickDetectPaths}.
 *
 * This module has no imports, so `types/modelDetect.ts` can derive from it without a cycle.
 */

export const STT_DETECT_PATH_KEYS = [
  'encoder',
  'decoder',
  'joiner',
  'tokens',
  'bpeVocab',
  'paraformerModel',
  'ctcModel',
  'whisperEncoder',
  'whisperDecoder',
  'funasrEncoderAdaptor',
  'funasrLlm',
  'funasrEmbedding',
  'funasrTokenizer',
  'qwen3ConvFrontend',
  'qwen3Encoder',
  'qwen3Decoder',
  'qwen3Tokenizer',
  'cohereEncoder',
  'cohereDecoder',
  'moonshinePreprocessor',
  'moonshineEncoder',
  'moonshineUncachedDecoder',
  'moonshineCachedDecoder',
  'moonshineMergedDecoder',
  'fireRedEncoder',
  'fireRedDecoder',
  'canaryEncoder',
  'canaryDecoder',
  'dolphinModel',
  'omnilingualModel',
  'medasrModel',
  'telespeechCtcModel',
  'qnnModel',
  'qnnEncoder',
  'qnnPredictor',
  'qnnDecoder',
  'qnnJoiner',
] as const;
export type SttDetectPathKey = (typeof STT_DETECT_PATH_KEYS)[number];
export type SttDetectPaths = Partial<Record<SttDetectPathKey, string>>;

export const TTS_DETECT_PATH_KEYS = [
  'ttsModel',
  'tokens',
  'lexicon',
  'voices',
  'acousticModel',
  'vocoder',
  'encoder',
  'decoder',
  'lmFlow',
  'lmMain',
  'textConditioner',
  'vocabJson',
  'tokenScoresJson',
  'durationPredictor',
  'textEncoder',
  'vectorEstimator',
  'ttsJson',
  'unicodeIndexer',
  'voiceStyle',
] as const;
export type TtsDetectPathKey = (typeof TTS_DETECT_PATH_KEYS)[number];
export type TtsDetectPaths = Partial<Record<TtsDetectPathKey, string>>;

export const VAD_DETECT_PATH_KEYS = ['model'] as const;
export type VadDetectPathKey = (typeof VAD_DETECT_PATH_KEYS)[number];
export type VadDetectPaths = Partial<Record<VadDetectPathKey, string>>;

export const ENHANCEMENT_DETECT_PATH_KEYS = [
  'model',
  'enrollModel',
  'chunkModel',
] as const;
export type EnhancementDetectPathKey =
  (typeof ENHANCEMENT_DETECT_PATH_KEYS)[number];
export type EnhancementDetectPaths = Partial<
  Record<EnhancementDetectPathKey, string>
>;

export const SEPARATION_DETECT_PATH_KEYS = [
  'vocals',
  'accompaniment',
  'model',
] as const;
export type SeparationDetectPathKey =
  (typeof SEPARATION_DETECT_PATH_KEYS)[number];
export type SeparationDetectPaths = Partial<
  Record<SeparationDetectPathKey, string>
>;

export const SPEAKER_EMBEDDING_DETECT_PATH_KEYS = ['model'] as const;
export type SpeakerEmbeddingDetectPathKey =
  (typeof SPEAKER_EMBEDDING_DETECT_PATH_KEYS)[number];
export type SpeakerEmbeddingDetectPaths = Partial<
  Record<SpeakerEmbeddingDetectPathKey, string>
>;

export const DIARIZATION_DETECT_PATH_KEYS = ['model', 'metadata'] as const;
export type DiarizationDetectPathKey =
  (typeof DIARIZATION_DETECT_PATH_KEYS)[number];
export type DiarizationDetectPaths = Partial<
  Record<DiarizationDetectPathKey, string>
>;

export const PUNCTUATION_DETECT_PATH_KEYS = [
  'ct_transformer',
  'cnn_bilstm',
  'bpe_vocab',
] as const;
export type PunctuationDetectPathKey =
  (typeof PUNCTUATION_DETECT_PATH_KEYS)[number];
export type PunctuationDetectPaths = Partial<
  Record<PunctuationDetectPathKey, string>
>;

export const ALIGNMENT_DETECT_PATH_KEYS = ['model', 'vocab'] as const;
export type AlignmentDetectPathKey =
  (typeof ALIGNMENT_DETECT_PATH_KEYS)[number];
export type AlignmentDetectPaths = Partial<
  Record<AlignmentDetectPathKey, string>
>;

export const OCR_DETECT_PATH_KEYS = [
  'det',
  'rec',
  'cls',
  /** Recognition dictionary (yml/txt); native key `rec_dict`. */
  'rec_dict',
  /** `ocr_manifest.json` — doctr and doc_vlm. */
  'manifest',
  /** `vision_encoder.onnx` — doc_vlm. */
  'vision_encoder',
  /** `vision_encoder.onnx_data` — doc_vlm. */
  'vision_encoder_data',
  /** `embed_tokens.onnx` — doc_vlm. */
  'embed_tokens',
  /** `embed_tokens.onnx_data` — doc_vlm. */
  'embed_tokens_data',
  /** `embedding.onnx` — paddleocr_vl. */
  'embedding',
  /** `embedding.onnx_data` — paddleocr_vl. */
  'embedding_data',
  /** `decoder_model_merged.onnx` — doc_vlm. `decoder.onnx` — paddleocr_vl. */
  'decoder',
  /** `decoder_model_merged.onnx_data` — doc_vlm. */
  'decoder_data',
  /** `tokenizer.json` — doc_vlm / nemotron_parse / paddleocr_vl. */
  'tokenizer',
  /** `patch_embed.onnx` — nemotron_parse. */
  'patch_embed',
  /** `patch_embed.onnx_data` — nemotron_parse. */
  'patch_embed_data',
  /** `pos_embed.npy` — nemotron_parse. */
  'pos_embed',
] as const;
export type OcrDetectPathKey = (typeof OCR_DETECT_PATH_KEYS)[number];
export type OcrDetectPaths = Partial<Record<OcrDetectPathKey, string>>;

export const LANGUAGE_ID_DETECT_PATH_KEYS = ['encoder', 'decoder'] as const;
export type LanguageIdDetectPathKey =
  (typeof LANGUAGE_ID_DETECT_PATH_KEYS)[number];
export type LanguageIdDetectPaths = Partial<
  Record<LanguageIdDetectPathKey, string>
>;

export const KWS_DETECT_PATH_KEYS = [
  'encoder',
  'decoder',
  'joiner',
  'tokens',
  'keywords',
] as const;
export type KwsDetectPathKey = (typeof KWS_DETECT_PATH_KEYS)[number];
export type KwsDetectPaths = Partial<Record<KwsDetectPathKey, string>>;

export const AUDIO_TAGGING_DETECT_PATH_KEYS = ['model', 'labels'] as const;
export type AudioTaggingDetectPathKey =
  (typeof AUDIO_TAGGING_DETECT_PATH_KEYS)[number];
export type AudioTaggingDetectPaths = Partial<
  Record<AudioTaggingDetectPathKey, string>
>;

export const ONLINE_STT_DETECT_PATH_KEYS = [
  'encoder',
  'decoder',
  'joiner',
  'tokens',
  'model',
  'bpeVocab',
  'qnnModel',
  'qnnEncoder',
  'qnnPredictor',
  'qnnDecoder',
  'qnnJoiner',
] as const;
export type OnlineSttDetectPathKey =
  (typeof ONLINE_STT_DETECT_PATH_KEYS)[number];
export type OnlineSttDetectPaths = Partial<
  Record<OnlineSttDetectPathKey, string>
>;

/**
 * Picks the allowlisted keys of a native detect `paths` map: a key is kept when its value is a
 * non-empty string (whitespace-only counts as empty), stored trimmed. Keys outside `keys` are
 * dropped. Returns `undefined` for a non-object input or when nothing was kept.
 */
export function pickDetectPaths<const Keys extends readonly string[]>(
  raw: unknown,
  keys: Keys
): Partial<Record<Keys[number], string>> | undefined {
  if (raw == null || typeof raw !== 'object') {
    return undefined;
  }
  const source = raw as Record<string, unknown>;
  const out: Partial<Record<Keys[number], string>> = {};
  let count = 0;
  for (const key of keys as readonly Keys[number][]) {
    if (!Object.prototype.hasOwnProperty.call(source, key)) continue;
    const value = source[key];
    if (typeof value === 'string' && value.trim().length > 0) {
      out[key] = value.trim();
      count++;
    }
  }
  return count > 0 ? out : undefined;
}
