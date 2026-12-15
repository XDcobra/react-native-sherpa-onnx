import {
  assertInitBridgeShape,
  LANGUAGE_ID_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import type { LanguageIdInitBridgeOptions } from '../NativeSherpaOnnx';
import { encodeProviderRequest } from '../provider';
import type { LanguageIdInitializeOptions } from './types';
import { LanguageIdErrorCode } from './types';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { resolveLanguageIdCustomConfigPaths } from './customConfig';
import { sdkError } from '../sdkError';

export type { LanguageIdInitBridgeOptions };

async function buildLanguageIdInitBridgeOptionsUnchecked(
  options: LanguageIdInitializeOptions
): Promise<LanguageIdInitBridgeOptions> {
  const hasModelSource = options.modelSource != null;
  const hasCustomConfig = options.customConfig != null;

  if (!hasModelSource && !hasCustomConfig) {
    throw sdkError(
      LanguageIdErrorCode.INVALID_ARGUMENT,
      `Either modelSource or customConfig must be provided`
    );
  }

  if (hasModelSource && hasCustomConfig) {
    throw sdkError(
      LanguageIdErrorCode.INVALID_ARGUMENT,
      `Cannot provide both modelSource and customConfig`
    );
  }

  const sharedFields = {
    ...(options.tailPaddings !== undefined
      ? { tailPaddings: options.tailPaddings }
      : {}),
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
  };

  if (hasCustomConfig && options.customConfig) {
    const modelPaths = await resolveLanguageIdCustomConfigPaths(
      'whisper',
      options.customConfig
    );
    return {
      initMode: 'custom',
      modelType: 'whisper',
      modelPaths,
      ...sharedFields,
    };
  }

  // Auto: the native init detects the model in the directory (the quantization included) and
  // loads it, in one call.
  const modelDir = await resolveFileSourceForModelInit(
    options.modelSource as NonNullable<typeof options.modelSource>
  );
  return {
    initMode: 'auto',
    modelDir,
    modelType: 'auto',
    ...(options.quantization !== undefined
      ? { quantization: options.quantization }
      : {}),
    ...sharedFields,
  };
}

export async function buildLanguageIdInitBridgeOptions(
  ...args: Parameters<typeof buildLanguageIdInitBridgeOptionsUnchecked>
): ReturnType<typeof buildLanguageIdInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildLanguageIdInitBridgeOptionsUnchecked(...args),
    LANGUAGE_ID_INIT_SHAPE,
    'LANGUAGE_ID_INVALID_ARGUMENT',
    'language id init'
  );
}
