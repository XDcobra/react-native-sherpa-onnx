import {
  assertInitBridgeShape,
  TTS_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import type {
  TtsInitializeOptions,
  TtsModelType,
  TtsCustomInitializeOptions,
  TtsSynthesisOptions,
  TtsKittenModelOptions,
  TtsKokoroModelOptions,
  TtsMatchaModelOptions,
  TtsModelOptions,
  TtsUpdateOptions,
  TtsVitsModelOptions,
} from './types';
import { encodeProviderRequest } from '../provider';
import type { TtsInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveOfflineRunAudioBufferId } from '../audiobuffer';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import { resolveFileSource } from '../detect/resolveModelInput';
import {
  resolveTtsCustomConfigPaths,
  resolveTtsLexiconSources,
  TtsErrorCode,
} from './customConfig';
import { sdkError } from '../sdkError';
import { resolveOptionalFileSourceList } from '../nativeBridge/fileSourceBridgeHelpers';

export type FlattenedTtsModelNativeOptions = {
  noiseScale: number | undefined;
  noiseScaleW: number | undefined;
  lengthScale: number | undefined;
};

/**
 * Flatten model-specific options for the given model type to native init/update params.
 * When modelType is 'auto' or missing, returns undefined for all (native uses defaults).
 */
export function flattenTtsModelOptionsForNative(
  modelType: TtsModelType | undefined,
  modelOptions: TtsModelOptions | undefined
): FlattenedTtsModelNativeOptions {
  if (
    !modelOptions ||
    !modelType ||
    modelType === 'auto' ||
    modelType === 'zipvoice'
  ) {
    return {
      noiseScale: undefined,
      noiseScaleW: undefined,
      lengthScale: undefined,
    };
  }
  const block =
    modelType === 'vits'
      ? modelOptions.vits
      : modelType === 'matcha'
      ? modelOptions.matcha
      : modelType === 'kokoro'
      ? modelOptions.kokoro
      : modelType === 'kitten'
      ? modelOptions.kitten
      : modelType === 'pocket'
      ? modelOptions.pocket
      : modelType === 'supertonic'
      ? modelOptions.supertonic
      : undefined;
  if (!block) {
    return {
      noiseScale: undefined,
      noiseScaleW: undefined,
      lengthScale: undefined,
    };
  }
  const n = block as {
    noiseScale?: number;
    noiseScaleW?: number;
    lengthScale?: number;
  };
  return {
    noiseScale:
      n.noiseScale !== undefined && typeof n.noiseScale === 'number'
        ? n.noiseScale
        : undefined,
    noiseScaleW:
      n.noiseScaleW !== undefined && typeof n.noiseScaleW === 'number'
        ? n.noiseScaleW
        : undefined,
    lengthScale:
      n.lengthScale !== undefined && typeof n.lengthScale === 'number'
        ? n.lengthScale
        : undefined,
  };
}

function modelOptionsBagFromInit(
  options: TtsInitializeOptions
): TtsModelOptions | undefined {
  const mt = options.modelType;
  if (mt === undefined || mt === 'auto') {
    return undefined;
  }
  if (mt === 'zipvoice' || mt === 'pocket' || mt === 'supertonic') {
    return undefined;
  }
  if (!('modelOptions' in options) || options.modelOptions == null) {
    return undefined;
  }
  switch (mt) {
    case 'vits': {
      const mo = options.modelOptions as { vits: TtsVitsModelOptions };
      return { vits: mo.vits };
    }
    case 'matcha': {
      const mo = options.modelOptions as { matcha: TtsMatchaModelOptions };
      return { matcha: mo.matcha };
    }
    case 'kokoro': {
      const mo = options.modelOptions as { kokoro: TtsKokoroModelOptions };
      return { kokoro: mo.kokoro };
    }
    case 'kitten': {
      const mo = options.modelOptions as { kitten: TtsKittenModelOptions };
      return { kitten: mo.kitten };
    }
    default:
      return undefined;
  }
}

function ttsOption(key: string) {
  return { errorCode: 'TTS_INVALID_ARGUMENT', key };
}

function appendTtsScalarBridgeFields(
  options: TtsInitializeOptions,
  flat: FlattenedTtsModelNativeOptions
): Omit<
  TtsInitBridgeOptions,
  'initMode' | 'modelDir' | 'modelPaths' | 'modelType'
> {
  return {
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
    ...(flat.noiseScale !== undefined ? { noiseScale: flat.noiseScale } : {}),
    ...(flat.noiseScaleW !== undefined
      ? { noiseScaleW: flat.noiseScaleW }
      : {}),
    ...(flat.lengthScale !== undefined
      ? { lengthScale: flat.lengthScale }
      : {}),
    ...(options.maxNumSentences !== undefined
      ? { maxNumSentences: options.maxNumSentences }
      : {}),
    ...(options.silenceScale !== undefined
      ? { silenceScale: options.silenceScale }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
  };
}

export type { TtsInitBridgeOptions };

async function buildTtsInitBridgeOptionsUnchecked(
  options: TtsInitializeOptions
): Promise<TtsInitBridgeOptions> {
  const flat = flattenTtsModelOptionsForNative(
    options.modelType,
    modelOptionsBagFromInit(options)
  );
  // The shape of the scalar options first: a wrong type is named before any path is resolved.
  const scalarFields = assertInitBridgeShape(
    appendTtsScalarBridgeFields(options, flat),
    TTS_INIT_SHAPE,
    'TTS_INVALID_ARGUMENT',
    'TTS init'
  );
  const [ruleFsts, ruleFars] = await Promise.all([
    resolveOptionalFileSourceList(options.ruleFsts, ttsOption('ruleFsts')),
    resolveOptionalFileSourceList(options.ruleFars, ttsOption('ruleFars')),
  ]);
  const ruleFields = {
    ...(ruleFsts !== undefined ? { ruleFsts } : {}),
    ...(ruleFars !== undefined ? { ruleFars } : {}),
  };

  if (options.initMode === 'custom') {
    const customOptions = options as TtsCustomInitializeOptions;
    const modelPaths = await resolveTtsCustomConfigPaths(
      customOptions.modelType,
      customOptions.customConfig
    );
    return {
      initMode: 'custom',
      modelType: customOptions.modelType,
      modelPaths,
      ...scalarFields,
      ...ruleFields,
    };
  }

  const modelDir = await resolveFileSource(options.modelSource, 'dir');
  const lexicon =
    options.lexicon !== undefined
      ? await resolveTtsLexiconSources(options.modelType, options.lexicon)
      : undefined;
  return {
    initMode: 'auto',
    modelDir,
    modelType: options.modelType ?? 'auto',
    ...(options.quantization !== undefined
      ? { quantization: options.quantization }
      : {}),
    ...(options.lexiconLanguageId !== undefined
      ? { lexiconLanguageId: options.lexiconLanguageId }
      : {}),
    ...(lexicon !== undefined ? { lexicon } : {}),
    ...scalarFields,
    ...ruleFields,
  };
}

export async function buildTtsInitBridgeOptions(
  ...args: Parameters<typeof buildTtsInitBridgeOptionsUnchecked>
): ReturnType<typeof buildTtsInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    await buildTtsInitBridgeOptionsUnchecked(...args),
    TTS_INIT_SHAPE,
    'TTS_INVALID_ARGUMENT',
    'TTS init'
  );
}

export function expandTtsUpdateOptions(opts: TtsUpdateOptions): {
  modelType: TtsModelType | undefined;
  modelOptions: TtsModelOptions | undefined;
} {
  if (!('modelType' in opts) || opts.modelType === undefined) {
    return { modelType: undefined, modelOptions: undefined };
  }
  if (opts.modelType === 'auto') {
    return { modelType: 'auto', modelOptions: undefined };
  }
  const mt = opts.modelType;
  if (mt === 'zipvoice' || mt === 'pocket' || mt === 'supertonic') {
    return { modelType: mt, modelOptions: undefined };
  }
  const mo = opts.modelOptions;
  if (mo == null) {
    return { modelType: mt, modelOptions: undefined };
  }
  switch (mt) {
    case 'vits': {
      const b = mo as { vits: TtsVitsModelOptions };
      return { modelType: mt, modelOptions: { vits: b.vits } };
    }
    case 'matcha': {
      const b = mo as { matcha: TtsMatchaModelOptions };
      return { modelType: mt, modelOptions: { matcha: b.matcha } };
    }
    case 'kokoro': {
      const b = mo as { kokoro: TtsKokoroModelOptions };
      return { modelType: mt, modelOptions: { kokoro: b.kokoro } };
    }
    case 'kitten': {
      const b = mo as { kitten: TtsKittenModelOptions };
      return { modelType: mt, modelOptions: { kitten: b.kitten } };
    }
    default:
      return { modelType: mt, modelOptions: undefined };
  }
}

/**
 * Convert TtsSynthesisOptions to a flat object for the native bridge.
 * VoiceClone reference audio is passed as a buffer ID (not raw samples).
 */
/**
 * Native `GenerationConfig.extra` is a string map, and the platforms drop or
 * reject other value types in different ways. Numbers and booleans are sent as
 * strings; `undefined` / `null` entries are left out.
 *
 * @throws {Error} `TTS_INVALID_ARGUMENT` — a value is not a string, finite number or boolean.
 */
function toNativeExtra(
  extra: Record<string, string | number | boolean | null | undefined>
): Record<string, string> {
  const out: Record<string, string> = {};
  for (const [key, value] of Object.entries(extra)) {
    if (value === undefined || value === null) continue;
    if (typeof value === 'string') {
      out[key] = value;
    } else if (
      (typeof value === 'number' && Number.isFinite(value)) ||
      typeof value === 'boolean'
    ) {
      out[key] = String(value);
    } else {
      throw sdkError(
        'TTS_INVALID_ARGUMENT',
        `extra.${key} must be a string, a finite number or a boolean.`
      );
    }
  }
  return out;
}

export function toNativeSynthesisOptions(
  options?: TtsSynthesisOptions
): Record<string, unknown> | undefined {
  if (options == null) return undefined;
  const out: Record<string, unknown> = {};
  if (options.sid !== undefined) out.sid = options.sid;
  if (options.speed !== undefined) out.speed = options.speed;
  if (options.silenceScale !== undefined) {
    out.silenceScale = options.silenceScale;
  }
  if (options.numSteps !== undefined) out.numSteps = options.numSteps;
  if (options.phonemeCodepoints != null) {
    out.phonemeCodepoints = options.phonemeCodepoints;
  }
  if (options.tokens != null) {
    out.tokens = options.tokens;
  }
  if (options.lang !== undefined && options.lang.length > 0) {
    out.lang = options.lang;
  }
  if (options.extra != null) {
    const extra = toNativeExtra(options.extra);
    if (Object.keys(extra).length > 0) out.extra = extra;
  }
  if (options.voiceClone != null) {
    const vc = options.voiceClone;
    const refBufferId = resolveOfflineRunAudioBufferId(
      vc.referenceAudio as OfflineAudioBufferIdSource
    );
    out.referenceAudioBufferId = refBufferId;
    if (vc.kind === 'zipvoice') {
      const referenceText = vc.referenceText?.trim() ?? '';
      if (referenceText.length === 0) {
        throw sdkError(
          TtsErrorCode.INVALID_ARGUMENT,
          '[TTS] Zipvoice voice cloning requires a non-empty referenceText in voiceClone options.'
        );
      }
      out.referenceText = referenceText;
    } else if (vc.referenceText !== undefined) {
      out.referenceText = vc.referenceText.trim();
    }
  }
  return Object.keys(out).length > 0 ? out : undefined;
}
