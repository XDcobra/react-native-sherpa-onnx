import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { SpeakerEmbeddingConcreteModelType } from './types';

export const SpeakerEmbeddingErrorCode = {
  /** A method was called after `destroy()`. */
  DESTROYED: 'SPEAKER_EMBEDDING_DESTROYED',
  /** A blank instance id, an init option that is not usable, or a malformed input. */
  INVALID_ARGUMENT: 'SPEAKER_EMBEDDING_INVALID_ARGUMENT',
  /**
   * No usable extractor or manager for the id: never initialized, destroyed, or (an extractor)
   * its re-init failed (the id stays registered without an engine until an init succeeds or it is
   * destroyed).
   */
  INSTANCE_NOT_FOUND: 'SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND',
  /**
   * An init of the same extractor id (or a create of the same manager id) already runs, or a
   * running use of its engine (or the release of a destroyed instance's engine) did not end within
   * 10 s. Any init or create waits like this, a first one too. Nothing was released or loaded, the
   * engine is still usable. A destroy never waits and is never busy.
   */
  INSTANCE_BUSY: 'SPEAKER_EMBEDDING_INSTANCE_BUSY',
  /** `extractFromOfflineAudio` was stopped through `signal`; `name` is `'AbortError'`. */
  CANCELLED: 'SPEAKER_EMBEDDING_CANCELLED',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'SPEAKER_EMBEDDING_PROVIDER_FAILED',
  /**
   * The create call failed and its last attempt was `cpu` (or it failed before any attempt):
   * the model is the problem, not the provider. `error.userInfo.attempts` lists the attempts
   * made (empty when the call failed before the first one).
   */
  INIT_FAILED: 'SPEAKER_EMBEDDING_INIT_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'SPEAKER_EMBEDDING_OUT_OF_MEMORY',
  BUFFER_EMPTY: 'SPEAKER_EMBEDDING_BUFFER_EMPTY',
  BUFFER_KIND_MISMATCH: 'SPEAKER_EMBEDDING_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_FOUND: 'SPEAKER_EMBEDDING_BUFFER_NOT_FOUND',
  COMPUTE_FAILED: 'SPEAKER_EMBEDDING_COMPUTE_FAILED',
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  DESTROY_FAILED: 'SPEAKER_EMBEDDING_DESTROY_FAILED',
  DETECT_FAILED: 'SPEAKER_EMBEDDING_DETECT_FAILED',
  INTERNAL_ERROR: 'SPEAKER_EMBEDDING_INTERNAL_ERROR',
  MANAGER_FAILED: 'SPEAKER_EMBEDDING_MANAGER_FAILED',
} as const;

export type SpeakerEmbeddingErrorCode =
  (typeof SpeakerEmbeddingErrorCode)[keyof typeof SpeakerEmbeddingErrorCode];

export type SpeakerEmbeddingCustomPathKey = 'model';

export interface SpeakerEmbeddingCustomConfig {
  model: FileSource;
}

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `SPEAKER_EMBEDDING_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertSpeakerEmbeddingCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(
    customConfig,
    SpeakerEmbeddingErrorCode.INVALID_ARGUMENT
  );
}

export async function resolveSpeakerEmbeddingCustomConfigPaths(
  modelType: SpeakerEmbeddingConcreteModelType,
  customConfig: SpeakerEmbeddingCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.SpeakerEmbedding,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: SpeakerEmbeddingErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for speaker embedding modelType '${mt}'`,
  });
}
