import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { EnhancementConcreteModelType } from './types';

export const EnhancementErrorCode = {
  /** A method was called after `destroy()`. */
  DESTROYED: 'ENHANCEMENT_DESTROYED',
  /** A blank instance id, an init option that is not usable, or a malformed input. */
  INVALID_ARGUMENT: 'ENHANCEMENT_INVALID_ARGUMENT',
  /**
   * No usable engine for the instance id: never initialized, destroyed, or its re-init failed
   * (the id stays registered without an engine until an init succeeds or it is destroyed).
   */
  INSTANCE_NOT_FOUND: 'ENHANCEMENT_INSTANCE_NOT_FOUND',
  /**
   * An init of the same instance id already runs, or a running use of its engine (or the release of
   * a destroyed instance's engine) did not end within 10 s. Any init waits like this, a first init
   * too. Nothing was released or loaded, the engine is still usable. A destroy never waits and is
   * never busy.
   */
  INSTANCE_BUSY: 'ENHANCEMENT_INSTANCE_BUSY',
  BUFFER_NOT_FOUND: 'ENHANCEMENT_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'ENHANCEMENT_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'ENHANCEMENT_BUFFER_NOT_RECORDING',
  /**
   * A pipeline start found a running pipeline of this engine that did not stop within the
   * replace wait (it keeps the engine).
   */
  PIPELINE_ALREADY_RUNNING: 'ENHANCEMENT_PIPELINE_ALREADY_RUNNING',
  SAMPLE_RATE_MISMATCH: 'ENHANCEMENT_SAMPLE_RATE_MISMATCH',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'ENHANCEMENT_PROVIDER_FAILED',
  /**
   * The create call failed and its last attempt was `cpu` (or it failed before any attempt):
   * the model is the problem, not the provider. `error.userInfo.attempts` lists the attempts
   * made (empty when the call failed before the first one).
   */
  INIT_FAILED: 'ENHANCEMENT_INIT_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'ENHANCEMENT_OUT_OF_MEMORY',
  BUFFER_EMPTY: 'ENHANCEMENT_BUFFER_EMPTY',
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  DESTROY_FAILED: 'ENHANCEMENT_DESTROY_FAILED',
  DETECT_FAILED: 'ENHANCEMENT_DETECT_FAILED',
  FAILED: 'ENHANCEMENT_FAILED',
  INVALID_SEGMENTATION: 'ENHANCEMENT_INVALID_SEGMENTATION',
  OUTPUT_NOT_EMPTY: 'ENHANCEMENT_OUTPUT_NOT_EMPTY',
} as const;

export type EnhancementErrorCode =
  (typeof EnhancementErrorCode)[keyof typeof EnhancementErrorCode];

export type GtcrnDpdfnetCustomPathKey = 'model';

export type VoxLockCustomPathKey = 'enrollModel' | 'chunkModel';

export type EnhancementCustomPathKey =
  | GtcrnDpdfnetCustomPathKey
  | VoxLockCustomPathKey;

export interface GtcrnDpdfnetCustomConfig {
  model: FileSource;
}

export interface VoxLockCustomConfig {
  enrollModel: FileSource;
  chunkModel: FileSource;
}

export type EnhancementCustomConfigByModelType = {
  gtcrn: GtcrnDpdfnetCustomConfig;
  dpdfnet: GtcrnDpdfnetCustomConfig;
  voxlock: VoxLockCustomConfig;
};

export type EnhancementCustomConfig =
  EnhancementCustomConfigByModelType[EnhancementConcreteModelType];

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `ENHANCEMENT_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertEnhancementCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, EnhancementErrorCode.INVALID_ARGUMENT);
}

export async function resolveEnhancementCustomConfigPaths(
  modelType: EnhancementConcreteModelType,
  customConfig: EnhancementCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Enhancement,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: EnhancementErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for enhancement modelType '${mt}'`,
  });
}
