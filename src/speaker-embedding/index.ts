import SherpaOnnx from '../NativeSherpaOnnx';
import type { FileSource } from '../fileio/types';
import { resolveFileSourceForDetect } from '../detect/resolveModelInput';
import {
  publicLanguageHintsFromNative,
  readPublicLanguageRows,
} from '../model-languages';
import { ModelCategory, type QuantizationPreference } from '../download/types';
import { normalizeQuantization } from '../types/modelDetect';
import { isDetectionSource } from './types';
import type {
  DetectedModelEntry,
  DetectionSource,
  SpeakerEmbeddingDetectModelResult,
  SpeakerEmbeddingModelType,
} from './types';
import {
  pickDetectPaths,
  SPEAKER_EMBEDDING_DETECT_PATH_KEYS,
} from '../detect/detectPathKeys';

export type {
  DetectedModelEntry,
  DetectionSource,
  SpeakerEmbeddingConcreteModelType,
  SpeakerEmbeddingModelType,
  SpeakerEmbeddingDetectModelResult,
  SpeakerEmbeddingEngine,
  SpeakerEmbeddingExtractOptions,
  SpeakerEmbeddingExtractRange,
  SpeakerEmbeddingInitializeOptions,
  SpeakerEmbeddingManager,
} from './types';
export {
  DETECTION_SOURCES,
  isDetectionSource,
  SPEAKER_EMBEDDING_MODEL_TYPES,
} from './types';

export type {
  SpeakerEmbeddingCustomConfig,
  SpeakerEmbeddingCustomPathKey,
} from './customConfig';
export {
  SpeakerEmbeddingErrorCode,
  assertSpeakerEmbeddingCustomConfig,
  resolveSpeakerEmbeddingCustomConfigPaths,
} from './customConfig';

/**
 * Detect a speaker-embedding model layout from a `FileSource`.
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed `FileSource` or empty `auto.tryOrder`.
 * @throws {Error} `FILEIO_NOT_FOUND` — no matching path or URI exists.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened or resolved to a model path.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app`/`pad` path escaped the base dir whitelist.
 */
export async function detectSpeakerEmbeddingModel(
  source: FileSource,
  options?: {
    modelType?: SpeakerEmbeddingModelType;
    assetName?: string;
    quantization?: QuantizationPreference;
  }
): Promise<SpeakerEmbeddingDetectModelResult> {
  const resolved = await resolveFileSourceForDetect(source);
  const optionAssetName = options?.assetName?.trim();
  const assetName =
    optionAssetName && optionAssetName.length > 0
      ? optionAssetName
      : resolved.assetName;
  const raw = await SherpaOnnx.detectSpeakerEmbeddingModel(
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
    domain: ModelCategory.SpeakerEmbedding,
    modelType: raw.modelType,
    rawRows: readPublicLanguageRows(raw.languages),
  });
  const quantization = normalizeQuantization(raw.quantization);
  const paths = pickDetectPaths(raw.paths, SPEAKER_EMBEDDING_DETECT_PATH_KEYS);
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
    ...(paths ? { paths } : {}),
  };
}
