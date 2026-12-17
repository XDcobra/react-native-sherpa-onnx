/**
 * Unified model detection and FileSource → native model input resolution.
 *
 * Import from `react-native-sherpa-onnx/detect`.
 * User guide: `docs/model-detect.md` in the package repo.
 *
 * - {@link detectModel} / {@link detectModelsBatch} — category + type (native C++)
 * - {@link validateCustomModelPaths} / {@link getCustomModelPathRequirements} — custom-init path schema + validation (native C++)
 * - {@link resolveFileSource} — the one `FileSource` resolver: `'detect'` (`modelDir` + `assetName`), `'dir'`, `'file'`, `'files'` (supports `kind: 'auto'`)
 */

export {
  resolveFileSource,
  type FileSourceResolveMode,
  type ResolvedDetectInput,
} from './resolveModelInput';

export { qnnPackMatchesDevice, type QnnPackInfo } from '../qnn/qnnPack';

export {
  detectModel,
  detectModelsBatch,
  detectModelResultMatchesCategory,
  isQnnModelName,
  type DetectModelInput,
  type DetectModelMatchedResult,
  type DetectModelNameInput,
  type DetectModelOptions,
  type DetectModelResult,
  type DetectModelsBatchOptions,
} from './detectModel';

export {
  customModelPathFieldKeys,
  requiredCustomModelPathFieldKeys,
  type CustomModelPathField,
  type CustomModelPathFieldKind,
  type CustomModelPathRequirements,
} from './customModelPathRequirements';

export {
  getCustomModelPathRequirements,
  validateCustomModelPaths,
  type CustomModelPathCategory,
  type CustomModelPathValidationResult,
} from './validateCustomModelPaths';

export type {
  SttDetectPathKey,
  SttDetectPaths,
  TtsDetectPathKey,
  TtsDetectPaths,
  VadDetectPathKey,
  VadDetectPaths,
  EnhancementDetectPathKey,
  EnhancementDetectPaths,
  SeparationDetectPathKey,
  SeparationDetectPaths,
  SpeakerEmbeddingDetectPathKey,
  SpeakerEmbeddingDetectPaths,
  DiarizationDetectPathKey,
  DiarizationDetectPaths,
  PunctuationDetectPathKey,
  PunctuationDetectPaths,
  AlignmentDetectPathKey,
  AlignmentDetectPaths,
  OcrDetectPathKey,
  OcrDetectPaths,
  LanguageIdDetectPathKey,
  LanguageIdDetectPaths,
  KwsDetectPathKey,
  KwsDetectPaths,
  AudioTaggingDetectPathKey,
  AudioTaggingDetectPaths,
} from './detectPathKeys';

export type { DetectErrorCode } from './errorCodes';
