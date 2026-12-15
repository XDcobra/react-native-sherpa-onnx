import {
  assertInitBridgeShape,
  ENHANCEMENT_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import type {
  EnhancementAutoInitializeOptions,
  EnhancementCustomInitializeOptions,
  EnhancementInitializeOptions,
} from './types';
import { encodeProviderRequest } from '../provider';
import type { EnhancementInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { resolveEnhancementCustomConfigPaths } from './customConfig';

export type { EnhancementInitBridgeOptions };

function appendSharedInitBridgeFields(
  options: EnhancementInitializeOptions
): Omit<
  EnhancementInitBridgeOptions,
  'initMode' | 'modelDir' | 'modelPaths' | 'modelType'
> {
  return {
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
  };
}

async function buildEnhancementInitBridgeOptionsUnchecked(
  options: EnhancementInitializeOptions
): Promise<EnhancementInitBridgeOptions> {
  const sharedFields = appendSharedInitBridgeFields(options);

  if (options.initMode === 'custom') {
    const customOptions = options as EnhancementCustomInitializeOptions;
    const modelPaths = await resolveEnhancementCustomConfigPaths(
      customOptions.modelType,
      customOptions.customConfig
    );
    return {
      initMode: 'custom',
      modelType: customOptions.modelType,
      modelPaths,
      ...sharedFields,
    };
  }

  const autoOptions = options as EnhancementAutoInitializeOptions;
  const modelDir = await resolveFileSourceForModelInit(autoOptions.modelSource);
  return {
    initMode: 'auto',
    modelDir,
    modelType: autoOptions.modelType ?? 'auto',
    ...(autoOptions.quantization !== undefined
      ? { quantization: autoOptions.quantization }
      : {}),
    ...sharedFields,
  };
}

export async function buildEnhancementInitBridgeOptions(
  ...args: Parameters<typeof buildEnhancementInitBridgeOptionsUnchecked>
): ReturnType<typeof buildEnhancementInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildEnhancementInitBridgeOptionsUnchecked(...args),
    ENHANCEMENT_INIT_SHAPE,
    'ENHANCEMENT_INVALID_ARGUMENT',
    'enhancement init'
  );
}
