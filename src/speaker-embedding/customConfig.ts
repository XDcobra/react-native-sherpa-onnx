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
  INVALID_ARGUMENT: 'SPEAKER_EMBEDDING_INVALID_ARGUMENT',
  /** `extractFromOfflineAudio` was stopped through `signal`; `name` is `'AbortError'`. */
  CANCELLED: 'SPEAKER_EMBEDDING_CANCELLED',
  /**
   * A run failed under an execution provider other than cpu (Core ML, NNAPI,
   * XNNPACK, ...). `error.userInfo.provider` names it; re-create the engine
   * with `provider: 'cpu'` to continue.
   */
  PROVIDER_FAILED: 'SPEAKER_EMBEDDING_PROVIDER_FAILED',
} as const;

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
