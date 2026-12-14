import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { KwsConcreteModelType } from './types';

export const KwsErrorCode = {
  /** A method was called after `destroy()`. */
  DESTROYED: 'KWS_DESTROYED',
  INVALID_ARGUMENT: 'KWS_INVALID_ARGUMENT',
  BUFFER_NOT_FOUND: 'KWS_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'KWS_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'KWS_BUFFER_NOT_RECORDING',
  SAMPLE_RATE_MISMATCH: 'KWS_SAMPLE_RATE_MISMATCH',
  /** A pipeline start while a pipeline of this engine still runs (one stream per engine). */
  PIPELINE_ALREADY_RUNNING: 'KWS_PIPELINE_ALREADY_RUNNING',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'KWS_PROVIDER_FAILED',
  /**
   * The create call failed and its last attempt was `cpu` (or it failed before any attempt):
   * the model is the problem, not the provider. `error.userInfo.attempts` lists the attempts
   * made (empty when the call failed before the first one).
   */
  INIT_FAILED: 'KWS_INIT_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'KWS_OUT_OF_MEMORY',
  DESTROY_FAILED: 'KWS_DESTROY_FAILED',
  DETECT_FAILED: 'KWS_DETECT_FAILED',
  INTERNAL_ERROR: 'KWS_INTERNAL_ERROR',
  PIPELINE_INSTANCE_NOT_FOUND: 'KWS_PIPELINE_INSTANCE_NOT_FOUND',
  CHANNEL_COUNT_MISMATCH: 'KWS_CHANNEL_COUNT_MISMATCH',
} as const;

export type KwsCustomPathKey =
  | 'encoder'
  | 'decoder'
  | 'joiner'
  | 'tokens'
  | 'keywords';

export interface KwsCustomConfig {
  encoder: FileSource;
  decoder: FileSource;
  joiner: FileSource;
  tokens: FileSource;
  keywords: FileSource;
}

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `KWS_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertKwsCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, KwsErrorCode.INVALID_ARGUMENT);
}

export async function resolveKwsCustomConfigPaths(
  modelType: KwsConcreteModelType,
  customConfig: KwsCustomConfig
): Promise<Record<KwsCustomPathKey, string>> {
  const paths = await resolveCustomModelConfigPaths({
    category: ModelCategory.Kws,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: KwsErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for KWS modelType '${mt}'`,
  });
  return paths as Record<KwsCustomPathKey, string>;
}
