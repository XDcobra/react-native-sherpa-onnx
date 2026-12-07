import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { AlignmentConcreteModelType } from './types';

export const AlignmentErrorCode = {
  INVALID_ARGUMENT: 'ALIGNMENT_INVALID_ARGUMENT',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'ALIGNMENT_PROVIDER_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'ALIGNMENT_OUT_OF_MEMORY',
} as const;

export type AlignmentCustomPathKey = 'model' | 'vocab';

export interface AlignmentCustomConfig {
  model: FileSource;
  /** Optional HF vocab.json sidecar. */
  vocab?: FileSource;
}

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `ALIGNMENT_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertAlignmentCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, AlignmentErrorCode.INVALID_ARGUMENT);
}

export async function resolveAlignmentCustomConfigPaths(
  modelType: AlignmentConcreteModelType,
  customConfig: AlignmentCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Alignment,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: AlignmentErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for alignment modelType '${mt}'`,
  });
}
