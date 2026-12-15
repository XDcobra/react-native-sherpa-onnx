import SherpaOnnx from '../NativeSherpaOnnx';
import { resolveFileSource } from '../detect/resolveModelInput';
import { mapDetectResult } from '../detect/mapDetectResult';
import { ModelCategory, type QuantizationPreference } from '../download/types';
import type { FileSource } from '../fileio/types';
import type {
  DiarizationDetectModelResult,
  DiarizationModelType,
} from './types';
import { DIARIZATION_DETECT_PATH_KEYS } from '../detect/detectPathKeys';

/**
 * Detect a diarization model layout without loading the engine.
 * @throws {Error} `FILEIO_INVALID_ARGUMENT` — malformed `FileSource` or empty `auto.tryOrder`.
 * @throws {Error} `FILEIO_NOT_FOUND` — no matching path or URI exists.
 * @throws {Error} `FILEIO_UNSUPPORTED_ON_PLATFORM` — source kind is not valid on this OS.
 * @throws {Error} `FILEIO_RESOLVE_FAILED` — source could not be opened or resolved to a model path.
 * @throws {Error} `FILEIO_PATH_TRAVERSAL_BLOCKED` — `app`/`pad` path escaped the base dir whitelist.
 */
export async function detectDiarizationModel(
  source: FileSource,
  options?: {
    modelType?: DiarizationModelType;
    assetName?: string;
    quantization?: QuantizationPreference;
  }
): Promise<DiarizationDetectModelResult> {
  const resolved = await resolveFileSource(source, 'detect');
  const optionAssetName = options?.assetName?.trim();
  const assetName =
    optionAssetName && optionAssetName.length > 0
      ? optionAssetName
      : resolved.assetName;
  const raw = await SherpaOnnx.detectDiarizationModel(
    resolved.modelDir,
    assetName,
    options?.modelType ?? null,
    options?.quantization ?? null
  );
  return mapDetectResult(
    raw,
    ModelCategory.Diarization,
    DIARIZATION_DETECT_PATH_KEYS
  );
}
