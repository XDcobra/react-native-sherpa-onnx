import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { VadConcreteModelType } from './types';

export const VadErrorCode = {
  /** A call on a destroyed engine. */
  DESTROYED: 'VAD_DESTROYED',
  /** A blank instance id, an init option that is not usable, or a malformed input. */
  INVALID_ARGUMENT: 'VAD_INVALID_ARGUMENT',
  /**
   * No usable engine for the instance id: never initialized, destroyed, or its re-init failed
   * (the id stays registered without an engine until an init succeeds or it is destroyed).
   */
  INSTANCE_NOT_FOUND: 'VAD_INSTANCE_NOT_FOUND',
  /**
   * An init or destroy of the same instance id already runs, or a running use of its engine did
   * not end within the wait: nothing was released or loaded, the engine is still usable.
   */
  INSTANCE_BUSY: 'VAD_INSTANCE_BUSY',
  BUFFER_NOT_FOUND: 'VAD_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'VAD_BUFFER_KIND_MISMATCH',
  /** An offline run's audio input buffer holds no samples. */
  BUFFER_EMPTY: 'VAD_BUFFER_EMPTY',
  BUFFER_NOT_RECORDING: 'VAD_BUFFER_NOT_RECORDING',
  /**
   * A live `process` found a running pipeline of this engine: JS refuses a second start while
   * one runs, and a start whose running pipeline did not stop within the replace wait (it keeps
   * the engine) rejects with it too.
   */
  PIPELINE_ALREADY_RUNNING: 'VAD_PIPELINE_ALREADY_RUNNING',
  SAMPLE_RATE_MISMATCH: 'VAD_SAMPLE_RATE_MISMATCH',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'VAD_PROVIDER_FAILED',
  /**
   * The create call failed and its last attempt was `cpu` (or it failed before any attempt):
   * the model is the problem (not found, not detected, not loadable), not the provider. `error.userInfo.attempts` lists the attempts
   * made (empty when the call failed before the first one).
   */
  INIT_FAILED: 'VAD_INIT_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'VAD_OUT_OF_MEMORY',
  DESTROY_FAILED: 'VAD_DESTROY_FAILED',
  DETECT_FAILED: 'VAD_DETECT_FAILED',
  FAILED: 'VAD_FAILED',
  INTERNAL_ERROR: 'VAD_INTERNAL_ERROR',
  PIPELINE_NOT_FOUND: 'VAD_PIPELINE_NOT_FOUND',
} as const;

export type VadErrorCode = (typeof VadErrorCode)[keyof typeof VadErrorCode];

export type VadCustomPathKey = 'model';

export interface VadCustomConfig {
  model: FileSource;
}

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `VAD_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertVadCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, VadErrorCode.INVALID_ARGUMENT);
}

export async function resolveVadCustomConfigPaths(
  modelType: VadConcreteModelType,
  customConfig: VadCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Vad,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: VadErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for VAD modelType '${mt}'`,
  });
}
