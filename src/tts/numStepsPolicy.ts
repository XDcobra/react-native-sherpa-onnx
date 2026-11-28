import type {
  TtsModelType,
  TtsLivePipelineOptions,
  TtsSynthesisOptions,
} from './types';
import { sdkError } from '../sdkError';

const NUM_STEPS_MODEL_TYPES: ReadonlySet<TtsModelType> = new Set([
  'supertonic',
  'zipvoice',
  'pocket',
]);

const NUM_STEPS_REQUIRES_VOICE_CLONE: ReadonlySet<TtsModelType> = new Set([
  'zipvoice',
  'pocket',
]);

export type TtsNumStepsOptions = Pick<
  TtsSynthesisOptions | TtsLivePipelineOptions,
  'numSteps' | 'voiceClone'
>;

/**
 * True when upstream sherpa-onnx honors `GenerationConfig.num_steps` for this model.
 * Supertonic uses steps without reference audio; Zipvoice/Pocket need voice cloning.
 */
export function supportsNumSteps(modelType: TtsModelType | undefined): boolean {
  return (
    modelType != null &&
    modelType !== 'auto' &&
    NUM_STEPS_MODEL_TYPES.has(modelType)
  );
}

/**
 * True when `numSteps` is only meaningful together with voice cloning (Zipvoice / Pocket).
 */
export function requiresVoiceCloneForNumSteps(
  modelType: TtsModelType | undefined
): boolean {
  return (
    modelType != null &&
    modelType !== 'auto' &&
    NUM_STEPS_REQUIRES_VOICE_CLONE.has(modelType)
  );
}

function hasVoiceCloneReferenceAudio(
  options: TtsNumStepsOptions | undefined
): boolean {
  return options?.voiceClone?.referenceAudio != null;
}

/**
 * Fail-fast before the native bridge when `numSteps` is set but not applicable.
 * No-op when `numSteps` is omitted (upstream default).
 *
 * @throws {Error} `TTS_NUM_STEPS_UNSUPPORTED` — `numSteps` set on a model type that does not support it.
 * @throws {Error} `TTS_NUM_STEPS_REQUIRES_VOICE_CLONE` — zipvoice/pocket `numSteps` without `voiceClone.referenceAudio`.
 */
export function assertNumStepsOptions(
  modelType: TtsModelType | undefined,
  options: TtsNumStepsOptions | undefined
): void {
  if (options?.numSteps === undefined) {
    return;
  }

  if (!supportsNumSteps(modelType)) {
    const typeLabel = modelType ?? 'unknown';
    throw sdkError(
      'TTS_NUM_STEPS_UNSUPPORTED',
      `numSteps is not supported for model type "${typeLabel}". ` +
        'Supported: supertonic, zipvoice, pocket.'
    );
  }

  if (
    requiresVoiceCloneForNumSteps(modelType) &&
    !hasVoiceCloneReferenceAudio(options)
  ) {
    throw sdkError(
      'TTS_NUM_STEPS_REQUIRES_VOICE_CLONE',
      `numSteps for "${modelType}" requires voiceClone.referenceAudio.`
    );
  }
}
