import SherpaOnnx from '../NativeSherpaOnnx';
import type { FileSource } from '../fileio/types';
import { resolveFileSource } from '../detect/resolveModelInput';
import { mapDetectResult } from '../detect/mapDetectResult';
import { ModelCategory, type QuantizationPreference } from '../download/types';
import type {
  SpeakerEmbeddingDetectModelResult,
  SpeakerEmbeddingModelType,
} from './types';
import { SPEAKER_EMBEDDING_DETECT_PATH_KEYS } from '../detect/detectPathKeys';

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
  const resolved = await resolveFileSource(source, 'detect');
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
  return mapDetectResult(
    raw,
    ModelCategory.SpeakerEmbedding,
    SPEAKER_EMBEDDING_DETECT_PATH_KEYS
  );
}
