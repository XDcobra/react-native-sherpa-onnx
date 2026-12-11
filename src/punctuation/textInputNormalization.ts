/**
 * Normalizes text before it is passed to sherpa-onnx punctuation models.
 *
 * - Offline CT-Transformer looks every token up in lowercase itself and writes the original tokens
 *   to its output, so it keeps the input casing. It defaults to `'none'`.
 * - Online CNN-BiLSTM is trained on lowercase flowing text; ALL-CAPS ASR output degrades its
 *   punctuation quality. It defaults to `'lower'`.
 */

export type TextInputNormalization = 'none' | 'lower';

/** Default for offline CT-Transformer punctuate paths: keep the input casing. */
export const DEFAULT_OFFLINE_TEXT_INPUT_NORMALIZATION: TextInputNormalization =
  'none';

/** Default for streaming CNN-BiLSTM punctuate paths: lowercase before inference. */
export const DEFAULT_STREAMING_TEXT_INPUT_NORMALIZATION: TextInputNormalization =
  'lower';

export type PunctuationModelFamily = 'offline' | 'streaming';

export function defaultTextInputNormalization(
  family: PunctuationModelFamily
): TextInputNormalization {
  return family === 'offline'
    ? DEFAULT_OFFLINE_TEXT_INPUT_NORMALIZATION
    : DEFAULT_STREAMING_TEXT_INPUT_NORMALIZATION;
}

export function resolveTextInputNormalization(
  family: PunctuationModelFamily,
  value?: TextInputNormalization | null
): TextInputNormalization {
  if (value === 'none' || value === 'lower') {
    return value;
  }
  return defaultTextInputNormalization(family);
}

export function normalizePunctuationInputText(
  text: string,
  mode: TextInputNormalization
): string {
  if (mode === 'none' || text.length === 0) {
    return text;
  }
  return text.toLowerCase();
}
