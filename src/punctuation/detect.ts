import SherpaOnnx from '../NativeSherpaOnnx';
import type { FileSource } from '../fileio/types';
import { resolveFileSource } from '../detect/resolveModelInput';
import { mapDetectResult } from '../detect/mapDetectResult';
import { ModelCategory, type QuantizationPreference } from '../download/types';
import type { PunctuationDetectModelResult } from '../types/modelDetect';
import { modelDirectionMismatch } from '../detect/modelDirectionMismatch';
import { sdkError } from '../sdkError';
import type {
  StreamingPunctuationConcreteModelType,
  StreamingPunctuationModelType,
} from './streamingTypes';
import type { PunctuationModelType } from './types';
import { PUNCTUATION_DETECT_PATH_KEYS } from '../detect/detectPathKeys';

/**
 * Detect punctuation model layout (offline CT-Transformer vs online CNN-BiLSTM) without running inference.
 * `isStreaming` is forwarded from native detection: true when CNN-BiLSTM (online) is selected and the
 * ORT online-compatibility preflight passes; false for offline CT-Transformer and failed guards.
 *
 * When `success` is false (e.g. name-only / no file listing), `modelType` may still be set from the
 * native name heuristic for routing.
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed `FileSource` or empty `auto.tryOrder`.
 * @throws {Error} `FILEIO_NOT_FOUND` — no matching path or URI exists.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened or resolved to a model path.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app`/`pad` path escaped the base dir whitelist.
 */
export async function detectPunctuationModel(
  source: FileSource,
  options?: {
    modelType?: PunctuationModelType | StreamingPunctuationConcreteModelType;
    assetName?: string;
    quantization?: QuantizationPreference;
  }
): Promise<PunctuationDetectModelResult> {
  const resolved = await resolveFileSource(source, 'detect');
  const optionAssetName = options?.assetName?.trim();
  const assetName =
    optionAssetName && optionAssetName.length > 0
      ? optionAssetName
      : resolved.assetName;
  const raw = await SherpaOnnx.detectPunctuationModel(
    resolved.modelDir,
    assetName,
    options?.modelType ?? null,
    options?.quantization ?? null
  );
  return mapDetectResult(
    raw,
    ModelCategory.Punctuation,
    PUNCTUATION_DETECT_PATH_KEYS
  );
}

export async function createStreamingPunctuationConfig(
  modelDir: string,
  options?: { modelType?: StreamingPunctuationModelType }
): Promise<PunctuationDetectModelResult> {
  const requested = options?.modelType ?? 'auto';
  const detect = await detectPunctuationModel(
    { kind: 'fs', path: modelDir },
    { modelType: requested === 'auto' ? 'cnn_bilstm' : requested }
  );
  // Explicit cnn_bilstm detection still reports a CT-Transformer layout as a candidate.
  if (
    (detect.success && detect.isStreaming === false) ||
    detect.detectedModels.some(({ type }) => type === 'ct_transformer')
  ) {
    throw modelDirectionMismatch(
      'PUNCTUATION_INVALID_ARGUMENT',
      'createStreamingPunctuation',
      'streaming'
    );
  }
  if (
    !detect.success ||
    detect.isStreaming !== true ||
    detect.modelType !== 'cnn_bilstm'
  ) {
    if (typeof __DEV__ !== 'undefined' && __DEV__) {
      // Stable filter: [SherpaOnnx:punct]

      console.warn(
        '[SherpaOnnx:punct] createStreamingPunctuationConfig.reject',
        {
          modelDir,
          requested,
          success: detect.success,
          isStreaming: detect.isStreaming,
          modelType: detect.modelType,
          cnn_bilstm: detect.paths?.cnn_bilstm,
          bpe_vocab: detect.paths?.bpe_vocab,
          error: detect.error ?? null,
        }
      );
    }
    const suffix = detect.error ? `: ${detect.error}` : '';
    throw sdkError(
      'PUNCTUATION_INVALID_ARGUMENT',
      `StreamingPunctuationEngine requires an online-capable cnn_bilstm model${suffix}`
    );
  }
  return detect;
}
