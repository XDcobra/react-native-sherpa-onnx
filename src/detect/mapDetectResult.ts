import type { ModelCategory } from '../download/types';
import { publicLanguageHintsFromNative } from '../model-languages';
import { readPublicLanguageRows } from '../model-languages/resolvePublicLanguageHints';
import {
  normalizeQuantization,
  type ModelDetectResultBase,
} from '../types/modelDetect';
import {
  readDetectedModels,
  readDetectionSources,
  readDetectError,
} from './detectModelOutput';
import { pickDetectPaths } from './detectPathKeys';

type NativeFeatureDetectResult = {
  success: boolean;
  isStreaming?: unknown;
  error?: unknown;
  errorMessage?: unknown;
  detectedModels?: unknown;
  modelType?: unknown;
  languages?: unknown;
  quantization?: unknown;
  detectionSources?: unknown;
  paths?: unknown;
};

export function mapDetectResult<K extends string>(
  raw: NativeFeatureDetectResult,
  domain: ModelCategory,
  pathKeys: readonly K[],
  options?: {
    isStreaming?: boolean;
    modelKey?: string;
    acceptModelType?: (value: string) => boolean;
  }
): ModelDetectResultBase & { paths?: Partial<Record<K, string>> } {
  const modelType =
    typeof raw.modelType === 'string' &&
    raw.modelType.length > 0 &&
    (options?.acceptModelType?.(raw.modelType) ?? true)
      ? raw.modelType
      : undefined;
  const error = readDetectError(raw.error) ?? readDetectError(raw.errorMessage);
  const detectedModels = readDetectedModels(raw.detectedModels);
  const languages = publicLanguageHintsFromNative({
    domain,
    modelType,
    modelKey: options?.modelKey,
    rawRows: readPublicLanguageRows(raw.languages),
  });
  const quantization = normalizeQuantization(raw.quantization);
  const detectionSources = readDetectionSources(raw.detectionSources);
  const paths = pickDetectPaths(raw.paths, pathKeys);

  return {
    success: raw.success,
    isStreaming: options?.isStreaming ?? raw.isStreaming === true,
    detectedModels,
    ...(error ? { error } : {}),
    ...(modelType ? { modelType } : {}),
    ...(languages.length > 0 ? { languages } : {}),
    ...(quantization != null ? { quantization } : {}),
    ...(detectionSources.length > 0 ? { detectionSources } : {}),
    ...(paths ? { paths } : {}),
  };
}
