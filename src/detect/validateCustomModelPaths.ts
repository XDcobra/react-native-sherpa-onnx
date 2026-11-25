import { ModelCategory } from '../download/types';
import NativeSherpaOnnx from '../NativeSherpaOnnx';
import type {
  CustomModelPathField,
  CustomModelPathRequirements,
} from './customModelPathRequirements';

export type {
  CustomModelPathField,
  CustomModelPathFieldKind,
  CustomModelPathRequirements,
} from './customModelPathRequirements';

export {
  customModelPathFieldKeys,
  requiredCustomModelPathFieldKeys,
} from './customModelPathRequirements';

export type CustomModelPathCategory =
  | ModelCategory.Stt
  | 'stt_streaming'
  | ModelCategory.Tts
  | ModelCategory.Vad
  | ModelCategory.Enhancement
  | ModelCategory.Separation
  | ModelCategory.SpeakerEmbedding
  | ModelCategory.Diarization
  | ModelCategory.Punctuation
  | ModelCategory.Alignment
  | ModelCategory.LanguageId
  | ModelCategory.Kws
  | ModelCategory.AudioTagging;

export type CustomModelPathValidationResult = {
  ok: boolean;
  error?: string;
  missingRequired?: string[];
};

type NativeCustomModelPathField = {
  key?: string;
  required?: boolean;
  kind?: string;
};

type NativeCustomModelPathRequirements = {
  fields?: NativeCustomModelPathField[];
};

function normalizeCategory(category: CustomModelPathCategory | string): string {
  if (typeof category !== 'string') return category;
  // Native validate-custom uses ToLower; map camelCase enum values explicitly
  // so audioTagging → audiotagging (and speakerEmbedding → speakerembedding).
  if (category === ModelCategory.AudioTagging || category === 'audioTagging') {
    return 'audiotagging';
  }
  if (category === 'audio_tagging') {
    return 'audio_tagging';
  }
  return category;
}

function normalizeCustomModelPathField(
  field: NativeCustomModelPathField
): CustomModelPathField | null {
  if (!field.key) return null;
  return {
    key: field.key,
    required: field.required ?? false,
    kind: field.kind === 'dir' ? 'dir' : 'file',
  };
}

function normalizeCustomModelPathRequirements(
  raw: NativeCustomModelPathRequirements
): CustomModelPathRequirements {
  const fields = (raw.fields ?? [])
    .map(normalizeCustomModelPathField)
    .filter((field): field is CustomModelPathField => field != null);

  return { fields };
}

/**
 * Validate custom-init path keys for a category + model type.
 * Schema / missing-field failures return `{ ok: false }` and do not throw.
 *
 * @throws {Error} `DETECT_VALIDATE_FAILED` — native custom-path validation failed.
 */
export async function validateCustomModelPaths(
  category: CustomModelPathCategory | string,
  modelType: string,
  paths: Readonly<Record<string, string>>
): Promise<CustomModelPathValidationResult> {
  const raw = await NativeSherpaOnnx.validateCustomModelPaths(
    normalizeCategory(category),
    modelType,
    paths
  );
  return {
    ok: raw.ok ?? false,
    error: raw.error,
    missingRequired: raw.missingRequired,
  };
}

export async function getCustomModelPathRequirements(
  category: CustomModelPathCategory | string,
  modelType: string
): Promise<CustomModelPathRequirements> {
  const raw = await NativeSherpaOnnx.getCustomModelPathRequirements(
    normalizeCategory(category),
    modelType
  );
  return normalizeCustomModelPathRequirements(raw);
}
