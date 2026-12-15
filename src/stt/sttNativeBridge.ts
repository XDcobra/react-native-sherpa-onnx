import {
  assertInitBridgeShape,
  STREAMING_STT_INIT_SHAPE,
  STT_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import type {
  SttAutoInitializeOptions,
  SttCustomInitializeOptions,
  SttInitializeOptions,
  SttInitializeOptionsBase,
} from './types';
import { encodeProviderRequest } from '../provider';
import type {
  StreamingSttInitBridgeOptions,
  SttInitBridgeOptions,
} from '../nativeBridge/initBridgeTypes';
import type { StreamingSttInitializeOptions } from './streamingTypes';
import { resolveStreamingSttCustomConfigPaths } from './streamingCustomConfig';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import {
  resolveOptionalFileSourceList,
  resolveOptionalFileSourcePath,
} from '../nativeBridge/fileSourceBridgeHelpers';
import { resolveSttCustomConfigPaths } from './customConfig';

export type { StreamingSttInitBridgeOptions, SttInitBridgeOptions };

function appendSharedInitBridgeFields(
  options: SttInitializeOptionsBase,
  resolved: {
    hotwordsFile?: string;
    bpeVocab?: string;
    ruleFsts?: string;
    ruleFars?: string;
  }
): Omit<
  SttInitBridgeOptions,
  'initMode' | 'modelDir' | 'modelPaths' | 'modelType' | 'quantization'
> {
  return {
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
    ...(resolved.hotwordsFile !== undefined
      ? { hotwordsFile: resolved.hotwordsFile }
      : {}),
    ...(options.hotwordsScore !== undefined
      ? { hotwordsScore: options.hotwordsScore }
      : {}),
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
    ...(resolved.ruleFsts !== undefined ? { ruleFsts: resolved.ruleFsts } : {}),
    ...(resolved.ruleFars !== undefined ? { ruleFars: resolved.ruleFars } : {}),
    ...(options.dither !== undefined ? { dither: options.dither } : {}),
    ...(options.modelOptions !== undefined
      ? { modelOptions: options.modelOptions }
      : {}),
    ...(options.modelingUnit !== undefined
      ? { modelingUnit: options.modelingUnit }
      : {}),
    ...(resolved.bpeVocab !== undefined ? { bpeVocab: resolved.bpeVocab } : {}),
  };
}

export function sttOption(key: string) {
  return { errorCode: 'STT_INVALID_ARGUMENT', key };
}

async function resolveSharedFilePaths(
  options: Pick<
    SttInitializeOptionsBase,
    'hotwordsFile' | 'bpeVocab' | 'ruleFsts' | 'ruleFars'
  >
): Promise<{
  hotwordsFile?: string;
  bpeVocab?: string;
  ruleFsts?: string;
  ruleFars?: string;
}> {
  const [hotwordsFile, bpeVocab, ruleFsts, ruleFars] = await Promise.all([
    resolveOptionalFileSourcePath(
      options.hotwordsFile,
      sttOption('hotwordsFile')
    ),
    resolveOptionalFileSourcePath(options.bpeVocab, sttOption('bpeVocab')),
    resolveOptionalFileSourceList(options.ruleFsts, sttOption('ruleFsts')),
    resolveOptionalFileSourceList(options.ruleFars, sttOption('ruleFars')),
  ]);
  return {
    ...(hotwordsFile !== undefined ? { hotwordsFile } : {}),
    ...(bpeVocab !== undefined ? { bpeVocab } : {}),
    ...(ruleFsts !== undefined ? { ruleFsts } : {}),
    ...(ruleFars !== undefined ? { ruleFars } : {}),
  };
}

async function buildSttInitBridgeOptionsUnchecked(
  options: SttInitializeOptions
): Promise<SttInitBridgeOptions> {
  const sharedPaths = await resolveSharedFilePaths(options);
  const sharedFields = appendSharedInitBridgeFields(options, sharedPaths);

  if (options.initMode === 'custom') {
    const customOptions = options as SttCustomInitializeOptions;
    const modelPaths = await resolveSttCustomConfigPaths(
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

  const autoOptions = options as SttAutoInitializeOptions;
  const modelDir = await resolveFileSourceForModelInit(autoOptions.modelSource);
  return {
    initMode: 'auto',
    modelDir,
    ...(autoOptions.quantization !== undefined
      ? { quantization: autoOptions.quantization }
      : {}),
    ...(autoOptions.modelType !== undefined
      ? { modelType: autoOptions.modelType }
      : {}),
    ...sharedFields,
  };
}

export async function buildSttInitBridgeOptions(
  ...args: Parameters<typeof buildSttInitBridgeOptionsUnchecked>
): ReturnType<typeof buildSttInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildSttInitBridgeOptionsUnchecked(...args),
    STT_INIT_SHAPE,
    'STT_INVALID_ARGUMENT',
    'STT init'
  );
}

/**
 * Build bridge options for `initializeStreamingStt` (auto or custom init).
 */
async function buildStreamingSttInitBridgeOptionsUnchecked(
  options: StreamingSttInitializeOptions,
  resolvedModelType: string
): Promise<StreamingSttInitBridgeOptions> {
  const resolved = await resolveSharedFilePaths(options);
  const shared = appendStreamingInitBridgeFields(options, resolved);

  if (options.initMode === 'custom') {
    const modelPaths = await resolveStreamingSttCustomConfigPaths(
      options.modelType,
      options.customConfig
    );
    return {
      initMode: 'custom',
      modelType: resolvedModelType,
      modelPaths,
      ...shared,
    };
  }

  const modelDir = await resolveFileSourceForModelInit(options.modelSource);
  return {
    initMode: 'auto',
    modelDir,
    ...(options.quantization !== undefined
      ? { quantization: options.quantization }
      : {}),
    modelType: resolvedModelType,
    ...shared,
  };
}

export async function buildStreamingSttInitBridgeOptions(
  ...args: Parameters<typeof buildStreamingSttInitBridgeOptionsUnchecked>
): ReturnType<typeof buildStreamingSttInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildStreamingSttInitBridgeOptionsUnchecked(...args),
    STREAMING_STT_INIT_SHAPE,
    'STT_INVALID_ARGUMENT',
    'streaming STT init'
  );
}

function appendStreamingInitBridgeFields(
  options: StreamingSttInitializeOptions,
  resolved: {
    hotwordsFile?: string;
    bpeVocab?: string;
    ruleFsts?: string;
    ruleFars?: string;
  }
): Omit<
  StreamingSttInitBridgeOptions,
  'initMode' | 'modelDir' | 'modelPaths' | 'modelType'
> {
  const ep = options.endpointConfig;
  return {
    ...(options.enableEndpoint !== undefined
      ? { enableEndpoint: options.enableEndpoint }
      : {}),
    ...(options.decodingMethod !== undefined
      ? { decodingMethod: options.decodingMethod }
      : {}),
    ...(options.maxActivePaths !== undefined
      ? { maxActivePaths: options.maxActivePaths }
      : {}),
    ...(resolved.hotwordsFile !== undefined
      ? { hotwordsFile: resolved.hotwordsFile }
      : {}),
    ...(options.hotwordsScore !== undefined
      ? { hotwordsScore: options.hotwordsScore }
      : {}),
    ...(options.modelingUnit !== undefined
      ? { modelingUnit: options.modelingUnit }
      : {}),
    ...(resolved.bpeVocab !== undefined ? { bpeVocab: resolved.bpeVocab } : {}),
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
    ...(resolved.ruleFsts !== undefined ? { ruleFsts: resolved.ruleFsts } : {}),
    ...(resolved.ruleFars !== undefined ? { ruleFars: resolved.ruleFars } : {}),
    ...(options.dither !== undefined ? { dither: options.dither } : {}),
    ...(options.blankPenalty !== undefined
      ? { blankPenalty: options.blankPenalty }
      : {}),
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
    ...(ep?.rule1?.mustContainNonSilence !== undefined
      ? { rule1MustContainNonSilence: ep.rule1.mustContainNonSilence }
      : {}),
    ...(ep?.rule1?.minTrailingSilenceMs !== undefined
      ? { rule1MinTrailingSilenceMs: ep.rule1.minTrailingSilenceMs }
      : {}),
    ...(ep?.rule1?.minUtteranceLengthMs !== undefined
      ? { rule1MinUtteranceLengthMs: ep.rule1.minUtteranceLengthMs }
      : {}),
    ...(ep?.rule2?.mustContainNonSilence !== undefined
      ? { rule2MustContainNonSilence: ep.rule2.mustContainNonSilence }
      : {}),
    ...(ep?.rule2?.minTrailingSilenceMs !== undefined
      ? { rule2MinTrailingSilenceMs: ep.rule2.minTrailingSilenceMs }
      : {}),
    ...(ep?.rule2?.minUtteranceLengthMs !== undefined
      ? { rule2MinUtteranceLengthMs: ep.rule2.minUtteranceLengthMs }
      : {}),
    ...(ep?.rule3?.mustContainNonSilence !== undefined
      ? { rule3MustContainNonSilence: ep.rule3.mustContainNonSilence }
      : {}),
    ...(ep?.rule3?.minTrailingSilenceMs !== undefined
      ? { rule3MinTrailingSilenceMs: ep.rule3.minTrailingSilenceMs }
      : {}),
    ...(ep?.rule3?.minUtteranceLengthMs !== undefined
      ? { rule3MinUtteranceLengthMs: ep.rule3.minUtteranceLengthMs }
      : {}),
  };
}
