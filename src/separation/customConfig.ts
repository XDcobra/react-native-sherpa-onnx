import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { SeparationConcreteModelType } from './types';

export const SeparationErrorCode = {
  /** A method was called after `destroy()`. */
  DESTROYED: 'SEPARATION_DESTROYED',
  /** A blank instance id, an init option that is not usable, or a malformed input. */
  INVALID_ARGUMENT: 'SEPARATION_INVALID_ARGUMENT',
  /**
   * No usable engine for the instance id: never initialized, destroyed, or its re-init failed
   * (the id stays registered without an engine until an init succeeds or it is destroyed).
   */
  INSTANCE_NOT_FOUND: 'SEPARATION_INSTANCE_NOT_FOUND',
  /**
   * An init of the same instance id already runs, or a running use of its engine (or the release of
   * a destroyed instance's engine) did not end within 10 s. Any init waits like this, a first init
   * too. Nothing was released or loaded, the engine is still usable. A destroy never waits and is
   * never busy.
   */
  INSTANCE_BUSY: 'SEPARATION_INSTANCE_BUSY',
  BUFFER_NOT_FOUND: 'SEPARATION_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'SEPARATION_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'SEPARATION_BUFFER_NOT_RECORDING',
  /**
   * A pipeline start found a running pipeline of this engine that did not stop within the
   * replace wait (it keeps the engine).
   */
  PIPELINE_ALREADY_RUNNING: 'SEPARATION_PIPELINE_ALREADY_RUNNING',
  SAMPLE_RATE_MISMATCH: 'SEPARATION_SAMPLE_RATE_MISMATCH',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'SEPARATION_PROVIDER_FAILED',
  /**
   * The create call failed and its last attempt was `cpu` (or it failed before any attempt):
   * the model is the problem, not the provider. `error.userInfo.attempts` lists the attempts
   * made (empty when the call failed before the first one).
   */
  INIT_FAILED: 'SEPARATION_INIT_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'SEPARATION_OUT_OF_MEMORY',
  BUFFER_EMPTY: 'SEPARATION_BUFFER_EMPTY',
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  DESTROY_FAILED: 'SEPARATION_DESTROY_FAILED',
  DETECT_FAILED: 'SEPARATION_DETECT_FAILED',
  FAILED: 'SEPARATION_FAILED',
  OUTPUT_NOT_EMPTY: 'SEPARATION_OUTPUT_NOT_EMPTY',
  STEM_COUNT_MISMATCH: 'SEPARATION_STEM_COUNT_MISMATCH',
} as const;

export type SeparationErrorCode =
  (typeof SeparationErrorCode)[keyof typeof SeparationErrorCode];

export type SpleeterCustomPathKey = 'vocals' | 'accompaniment';

export type UvrCustomPathKey = 'model';

export interface SpleeterCustomConfig {
  vocals: FileSource;
  accompaniment: FileSource;
}

export interface UvrCustomConfig {
  model: FileSource;
}

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `SEPARATION_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertSeparationCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, SeparationErrorCode.INVALID_ARGUMENT);
}

export async function resolveSpleeterCustomConfigPaths(
  customConfig: SpleeterCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Separation,
    modelType: 'spleeter',
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: SeparationErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key) =>
      `Unknown customConfig key '${key}' for separation modelType 'spleeter'`,
  });
}

export async function resolveUvrCustomConfigPaths(
  customConfig: UvrCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Separation,
    modelType: 'uvr',
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: SeparationErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key) =>
      `Unknown customConfig key '${key}' for separation modelType 'uvr'`,
  });
}

export async function resolveSeparationCustomConfigPaths(
  modelType: SeparationConcreteModelType,
  customConfig: SpleeterCustomConfig | UvrCustomConfig
): Promise<Record<string, string>> {
  if (modelType === 'spleeter') {
    return resolveSpleeterCustomConfigPaths(
      customConfig as SpleeterCustomConfig
    );
  }
  return resolveUvrCustomConfigPaths(customConfig as UvrCustomConfig);
}
