import {
  assertInitBridgeShape,
  SEPARATION_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import type {
  SeparationAutoInitializeOptions,
  SeparationCustomInitializeOptions,
  SeparationInitializeOptions,
} from './types';
import { encodeProviderRequest } from '../provider';
import type { SeparationInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { resolveSeparationCustomConfigPaths } from './customConfig';

export type { SeparationInitBridgeOptions };

function appendSharedInitBridgeFields(
  options: SeparationInitializeOptions
): Omit<
  SeparationInitBridgeOptions,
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

async function buildSeparationInitBridgeOptionsUnchecked(
  options: SeparationInitializeOptions
): Promise<SeparationInitBridgeOptions> {
  const sharedFields = appendSharedInitBridgeFields(options);

  if (options.initMode === 'custom') {
    const customOptions = options as SeparationCustomInitializeOptions;
    const modelPaths = await resolveSeparationCustomConfigPaths(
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

  const autoOptions = options as SeparationAutoInitializeOptions;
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

export async function buildSeparationInitBridgeOptions(
  ...args: Parameters<typeof buildSeparationInitBridgeOptionsUnchecked>
): ReturnType<typeof buildSeparationInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildSeparationInitBridgeOptionsUnchecked(...args),
    SEPARATION_INIT_SHAPE,
    'SEPARATION_INVALID_ARGUMENT',
    'separation init'
  );
}
