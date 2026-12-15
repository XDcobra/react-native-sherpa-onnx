import {
  assertInitBridgeShape,
  VAD_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import { sdkError } from '../sdkError';
import type {
  VadAutoInitializeOptions,
  VadCustomInitializeOptions,
  VadInitializeOptions,
  VadConcreteModelType,
  VadModelType,
  VadRuntimeOptions,
  VadRuntimeTuningOptions,
} from './types';
import { encodeProviderRequest } from '../provider';
import type { VadInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveFileSource } from '../detect/resolveModelInput';
import { resolveVadCustomConfigPaths, VadErrorCode } from './customConfig';

export type { VadInitBridgeOptions };

/** The tuning fields cross under their public names (the native option rows); only the set ones. */
function flattenRuntimeTuning(
  tuning: VadRuntimeTuningOptions
): Pick<
  VadInitBridgeOptions,
  | 'scoreThreshold'
  | 'minSilenceDurationMs'
  | 'minSpeechDurationMs'
  | 'maxSpeechDurationMs'
  | 'windowSize'
> {
  return {
    ...(tuning.scoreThreshold !== undefined
      ? { scoreThreshold: tuning.scoreThreshold }
      : {}),
    ...(tuning.minSilenceDurationMs !== undefined
      ? { minSilenceDurationMs: tuning.minSilenceDurationMs }
      : {}),
    ...(tuning.minSpeechDurationMs !== undefined
      ? { minSpeechDurationMs: tuning.minSpeechDurationMs }
      : {}),
    ...(tuning.maxSpeechDurationMs !== undefined
      ? { maxSpeechDurationMs: tuning.maxSpeechDurationMs }
      : {}),
    ...(tuning.windowSize !== undefined
      ? { windowSize: tuning.windowSize }
      : {}),
  };
}

function resolveRuntimeTuningOptions(
  runtimeOptions: VadRuntimeOptions | undefined,
  modelType: VadConcreteModelType
): VadRuntimeTuningOptions | undefined {
  if (!runtimeOptions) {
    return undefined;
  }
  if (modelType === 'silero_vad') {
    if ('sileroVad' in runtimeOptions) {
      return runtimeOptions.sileroVad;
    }
    throw sdkError(
      VadErrorCode.INVALID_ARGUMENT,
      'VAD runtime options mismatch: expected sileroVad options for silero_vad model'
    );
  }
  if ('tenVad' in runtimeOptions) {
    return runtimeOptions.tenVad;
  }
  throw sdkError(
    VadErrorCode.INVALID_ARGUMENT,
    'VAD runtime options mismatch: expected tenVad options for ten_vad model'
  );
}

function runtimeTuningFromOptions(
  runtimeOptions: VadRuntimeOptions | undefined,
  modelType: VadModelType
): VadRuntimeTuningOptions | undefined {
  if (!runtimeOptions) {
    return undefined;
  }
  if (modelType === 'auto') {
    if ('sileroVad' in runtimeOptions && runtimeOptions.sileroVad) {
      return runtimeOptions.sileroVad;
    }
    if ('tenVad' in runtimeOptions && runtimeOptions.tenVad) {
      return runtimeOptions.tenVad;
    }
    return undefined;
  }
  return resolveRuntimeTuningOptions(runtimeOptions, modelType);
}

function appendSharedInitBridgeFields(
  options: VadInitializeOptions,
  modelTypeForTuning: VadModelType
): Omit<
  VadInitBridgeOptions,
  'initMode' | 'modelDir' | 'modelPaths' | 'modelType'
> {
  const tuning = runtimeTuningFromOptions(
    options.runtimeOptions,
    modelTypeForTuning
  );
  const flat = tuning ? flattenRuntimeTuning(tuning) : {};
  return {
    ...(options.sampleRate !== undefined
      ? { sampleRate: options.sampleRate }
      : {}),
    ...flat,
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
  };
}

async function buildVadInitBridgeOptionsUnchecked(
  options: VadInitializeOptions
): Promise<VadInitBridgeOptions> {
  const sharedFields = appendSharedInitBridgeFields(
    options,
    options.initMode === 'custom'
      ? options.modelType
      : options.modelType ?? 'auto'
  );

  if (options.initMode === 'custom') {
    const customOptions = options as VadCustomInitializeOptions;
    const modelPaths = await resolveVadCustomConfigPaths(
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

  const autoOptions = options as VadAutoInitializeOptions;
  const modelDir = await resolveFileSource(autoOptions.modelSource, 'dir');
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

export async function buildVadInitBridgeOptions(
  ...args: Parameters<typeof buildVadInitBridgeOptionsUnchecked>
): ReturnType<typeof buildVadInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildVadInitBridgeOptionsUnchecked(...args),
    VAD_INIT_SHAPE,
    'VAD_INVALID_ARGUMENT',
    'VAD init'
  );
}
