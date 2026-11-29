import type { FileSource } from '../fileio/types';
import { ModelCategory } from '../download/types';
import {
  assertCustomModelConfig,
  resolveCustomModelConfigPaths,
} from '../detect/customConfigResolver';
import type { VadConcreteModelType } from './types';

export const VadErrorCode = {
  INVALID_ARGUMENT: 'VAD_INVALID_ARGUMENT',
  /**
   * A run failed under an execution provider other than cpu (Core ML, NNAPI,
   * XNNPACK, ...). `error.userInfo.provider` names it; re-create the engine
   * with `provider: 'cpu'` to continue.
   */
  PROVIDER_FAILED: 'VAD_PROVIDER_FAILED',
} as const;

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
