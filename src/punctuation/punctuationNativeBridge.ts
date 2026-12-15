import {
  assertInitBridgeShape,
  PUNCTUATION_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import type {
  PunctuationAutoInitializeOptions,
  PunctuationCustomInitializeOptions,
  PunctuationInitializeOptions,
} from './types';
import { encodeProviderRequest } from '../provider';
import type {
  StreamingPunctuationAutoInitializeOptions,
  StreamingPunctuationCustomInitializeOptions,
  StreamingPunctuationInitializeOptions,
} from './streamingTypes';
import type { PunctuationInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import {
  resolvePunctuationCustomConfigPaths,
  resolveStreamingPunctuationCustomConfigPaths,
} from './customConfig';

export type { PunctuationInitBridgeOptions };

type PunctuationInitScalars = Pick<
  PunctuationInitBridgeOptions,
  'numThreads' | 'provider' | 'debug'
>;

function appendSharedInitBridgeFields(
  options: PunctuationInitializeOptions | StreamingPunctuationInitializeOptions
): PunctuationInitScalars {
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

async function buildPunctuationInitBridgeOptionsUnchecked(
  options: PunctuationInitializeOptions
): Promise<PunctuationInitBridgeOptions> {
  const sharedFields = appendSharedInitBridgeFields(options);

  if (options.initMode === 'custom') {
    const customOptions = options as PunctuationCustomInitializeOptions;
    const modelPaths = await resolvePunctuationCustomConfigPaths(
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

  const autoOptions = options as PunctuationAutoInitializeOptions;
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

export async function buildPunctuationInitBridgeOptions(
  ...args: Parameters<typeof buildPunctuationInitBridgeOptionsUnchecked>
): ReturnType<typeof buildPunctuationInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildPunctuationInitBridgeOptionsUnchecked(...args),
    PUNCTUATION_INIT_SHAPE,
    'PUNCTUATION_INVALID_ARGUMENT',
    'punctuation init'
  );
}

async function buildStreamingPunctuationInitBridgeOptionsUnchecked(
  options: StreamingPunctuationInitializeOptions
): Promise<PunctuationInitBridgeOptions> {
  const sharedFields = appendSharedInitBridgeFields(options);

  if (options.initMode === 'custom') {
    const customOptions =
      options as StreamingPunctuationCustomInitializeOptions;
    const modelPaths = await resolveStreamingPunctuationCustomConfigPaths(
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

  const autoOptions = options as StreamingPunctuationAutoInitializeOptions;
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

export async function buildStreamingPunctuationInitBridgeOptions(
  ...args: Parameters<
    typeof buildStreamingPunctuationInitBridgeOptionsUnchecked
  >
): ReturnType<typeof buildStreamingPunctuationInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildStreamingPunctuationInitBridgeOptionsUnchecked(...args),
    PUNCTUATION_INIT_SHAPE,
    'PUNCTUATION_INVALID_ARGUMENT',
    'streaming punctuation init'
  );
}
