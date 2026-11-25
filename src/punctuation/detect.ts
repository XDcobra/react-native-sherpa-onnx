import SherpaOnnx from '../NativeSherpaOnnx';
import type { FileSource } from '../fileio/types';
import { resolveFileSourceForDetect } from '../detect/resolveModelInput';
import {
  publicLanguageHintsFromNative,
  readPublicLanguageRows,
} from '../model-languages';
import { ModelCategory, type QuantizationPreference } from '../download/types';
import {
  isDetectionSource,
  normalizeQuantization,
  type DetectedModelEntry,
  type DetectionSource,
  type PunctuationDetectModelResult,
} from '../types/modelDetect';
import { sdkError } from '../sdkError';
import type {
  StreamingPunctuationConcreteModelType,
  StreamingPunctuationModelType,
} from './streamingTypes';
import type { PunctuationModelType } from './types';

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
  const resolved = await resolveFileSourceForDetect(source);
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
  const err = typeof raw.error === 'string' ? raw.error.trim() : '';
  const detectedModels: DetectedModelEntry[] = (raw.detectedModels ?? []).map(
    (m) => ({
      type: m.type,
      modelDir: m.modelDir,
    })
  );
  const detectionSources: DetectionSource[] = [];
  const rawSources = raw.detectionSources;
  if (Array.isArray(rawSources)) {
    for (const s of rawSources) {
      if (typeof s === 'string' && isDetectionSource(s)) {
        detectionSources.push(s);
      }
    }
  }
  const resolvedLanguages = publicLanguageHintsFromNative({
    domain: ModelCategory.Punctuation,
    modelType: raw.modelType,
    rawRows: readPublicLanguageRows(raw.languages),
  });
  const quantization = normalizeQuantization(raw.quantization);
  const paths = raw.paths;
  const isStreaming = raw.isStreaming === true;
  return {
    success: raw.success,
    isStreaming,
    ...(err.length > 0 ? { error: err } : {}),
    detectedModels,
    ...(raw.modelType != null && raw.modelType !== ''
      ? { modelType: raw.modelType }
      : {}),
    ...(resolvedLanguages.length > 0 ? { languages: resolvedLanguages } : {}),
    ...(quantization != null ? { quantization } : {}),
    ...(detectionSources.length > 0 ? { detectionSources } : {}),
    ...(paths != null
      ? {
          paths: {
            ...(typeof paths.ct_transformer === 'string' &&
            paths.ct_transformer.length > 0
              ? { ct_transformer: paths.ct_transformer }
              : {}),
            ...(typeof paths.cnn_bilstm === 'string' &&
            paths.cnn_bilstm.length > 0
              ? { cnn_bilstm: paths.cnn_bilstm }
              : {}),
            ...(typeof paths.bpe_vocab === 'string' &&
            paths.bpe_vocab.length > 0
              ? { bpe_vocab: paths.bpe_vocab }
              : {}),
          },
        }
      : {}),
  };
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
