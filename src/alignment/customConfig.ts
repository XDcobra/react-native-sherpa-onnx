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
  ANCHOR_OUT_OF_RANGE: 'ALIGNMENT_ANCHOR_OUT_OF_RANGE',
  ASR_HYPOTHESIS_MISSING: 'ALIGNMENT_ASR_HYPOTHESIS_MISSING',
  ASR_HYPOTHESIS_MISSING_TIMESTAMPS:
    'ALIGNMENT_ASR_HYPOTHESIS_MISSING_TIMESTAMPS',
  BUFFER_EMPTY: 'ALIGNMENT_BUFFER_EMPTY',
  BUFFER_KIND_MISMATCH: 'ALIGNMENT_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_FOUND: 'ALIGNMENT_BUFFER_NOT_FOUND',
  CHUNKS_MISSING: 'ALIGNMENT_CHUNKS_MISSING',
  DESTROY_FAILED: 'ALIGNMENT_DESTROY_FAILED',
  DESTROYED: 'ALIGNMENT_DESTROYED',
  DETECT_FAILED: 'ALIGNMENT_DETECT_FAILED',
  FAILED: 'ALIGNMENT_FAILED',
  FORCED_CTC_FAILED: 'ALIGNMENT_FORCED_CTC_FAILED',
  FORCED_CTC_STUCK: 'ALIGNMENT_FORCED_CTC_STUCK',
  GRANULARITY_INVALID: 'ALIGNMENT_GRANULARITY_INVALID',
  INIT_FAILED: 'ALIGNMENT_INIT_FAILED',
  /**
   * No usable engine for this id: never created or unknown to native code, or its re-init failed.
   * A call after `destroy()` is {@link AlignmentErrorCode.DESTROYED} instead. An accurate call on an engine created without a model is
   * `ALIGNMENT_MODEL_MISSING`, not this code.
   */
  INSTANCE_NOT_FOUND: 'ALIGNMENT_INSTANCE_NOT_FOUND',
  /**
   * An init of the id is already running, or the engine is still used by a native call that did
   * not end in time. Never a destroy.
   */
  INSTANCE_BUSY: 'ALIGNMENT_INSTANCE_BUSY',
  LINKER_FAILED: 'ALIGNMENT_LINKER_FAILED',
  LINKER_INPUT_INVALID: 'ALIGNMENT_LINKER_INPUT_INVALID',
  LINKER_NO_MAPPING: 'ALIGNMENT_LINKER_NO_MAPPING',
  MODEL_LOAD_FAILED: 'ALIGNMENT_MODEL_LOAD_FAILED',
  MODEL_MISSING: 'ALIGNMENT_MODEL_MISSING',
  MODEL_PATH_INVALID: 'ALIGNMENT_MODEL_PATH_INVALID',
  NATIVE_ACCURATE_FAILED: 'ALIGNMENT_NATIVE_ACCURATE_FAILED',
  NATIVE_UNKNOWN: 'ALIGNMENT_NATIVE_UNKNOWN',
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
