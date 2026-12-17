import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { PunctuationConcreteModelType } from './types';
import type { StreamingPunctuationConcreteModelType } from './streamingTypes';

export const PunctuationErrorCode = {
  /** A method was called after `destroy()`. */
  DESTROYED: 'PUNCTUATION_DESTROYED',
  INVALID_ARGUMENT: 'PUNCTUATION_INVALID_ARGUMENT',
  /**
   * The create call or a run failed under an execution provider other than cpu (Core ML,
   * NNAPI, XNNPACK, ...). `error.userInfo` is `{ provider, phase }`. `phase: 'init'`: every
   * attempt failed and the last one was not cpu (`provider` is that last attempt, `attempts`
   * lists all of them; call create again with a list that ends in `'cpu'`). `phase: 'run'`: a
   * run failed (re-create the engine with `provider: 'cpu'` to continue).
   */
  PROVIDER_FAILED: 'PUNCTUATION_PROVIDER_FAILED',
  /**
   * The create call failed and its last attempt was `cpu` (or it failed before any attempt):
   * the model is the problem, not the provider. `error.userInfo.attempts` lists the attempts
   * made (empty when the call failed before the first one).
   */
  INIT_FAILED: 'PUNCTUATION_INIT_FAILED',
  /**
   * The process ran out of memory (not an accelerator's own memory). At create it ends the
   * attempt list; `error.userInfo.attempts` lists what was tried.
   */
  OUT_OF_MEMORY: 'PUNCTUATION_OUT_OF_MEMORY',
  /** A punctuation run or pipeline failed natively (not a provider or memory failure). */
  FAILED: 'PUNCTUATION_FAILED',
  /**
   * No usable engine for the instance id: never initialized, destroyed, or its re-init failed
   * (the id stays registered without an engine until an init succeeds or it is destroyed).
   */
  INSTANCE_NOT_FOUND: 'PUNCTUATION_INSTANCE_NOT_FOUND',
  /**
   * An init of the same instance id already runs, or a running use of its engine (or the release of
   * a destroyed instance's engine) did not end within 10 s. Any init waits like this, a first init
   * too. Nothing was released or loaded, the engine is still usable. A destroy never waits and is
   * never busy.
   */
  INSTANCE_BUSY: 'PUNCTUATION_INSTANCE_BUSY',
  /** The model type could not be detected from the given files. */
  DETECT_FAILED: 'PUNCTUATION_DETECT_FAILED',
  BUFFER_NOT_FOUND: 'PUNCTUATION_BUFFER_NOT_FOUND',
  BUFFER_KIND_MISMATCH: 'PUNCTUATION_BUFFER_KIND_MISMATCH',
  BUFFER_NOT_RECORDING: 'PUNCTUATION_BUFFER_NOT_RECORDING',
  /**
   * A pipeline start found a running pipeline of this engine that did not stop within the
   * replace wait (it keeps the engine).
   */
  PIPELINE_ALREADY_RUNNING: 'PUNCTUATION_PIPELINE_ALREADY_RUNNING',
  DESTROY_FAILED: 'PUNCTUATION_DESTROY_FAILED',
  INTERNAL_ERROR: 'PUNCTUATION_INTERNAL_ERROR',
  PIPELINE_FAILED: 'PUNCTUATION_PIPELINE_FAILED',
} as const;

export type PunctuationErrorCode =
  (typeof PunctuationErrorCode)[keyof typeof PunctuationErrorCode];

export type PunctuationCustomPathKey = 'ct_transformer';

export type StreamingPunctuationCustomPathKey = 'cnn_bilstm' | 'bpe_vocab';

export interface PunctuationCustomConfig {
  ct_transformer: FileSource;
}

export interface StreamingPunctuationCustomConfig {
  cnn_bilstm: FileSource;
  bpe_vocab: FileSource;
}

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertPunctuationCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, PunctuationErrorCode.INVALID_ARGUMENT);
}

/**
 * Structural check: every present customConfig value must be a FileSource.
 * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — a customConfig value is not a FileSource.
 */
export function assertStreamingPunctuationCustomConfig(
  customConfig: Record<string, unknown>
): void {
  assertCustomModelConfig(customConfig, PunctuationErrorCode.INVALID_ARGUMENT);
}

export async function resolvePunctuationCustomConfigPaths(
  modelType: PunctuationConcreteModelType,
  customConfig: PunctuationCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Punctuation,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: PunctuationErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for offline punctuation modelType '${mt}'`,
  });
}

export async function resolveStreamingPunctuationCustomConfigPaths(
  modelType: StreamingPunctuationConcreteModelType,
  customConfig: StreamingPunctuationCustomConfig
): Promise<Record<string, string>> {
  return resolveCustomModelConfigPaths({
    category: ModelCategory.Punctuation,
    modelType,
    customConfig: customConfig as unknown as Record<string, unknown>,
    errorCode: PunctuationErrorCode.INVALID_ARGUMENT,
    unknownKeyMessage: (key, mt) =>
      `Unknown customConfig key '${key}' for streaming punctuation modelType '${mt}'`,
  });
}
