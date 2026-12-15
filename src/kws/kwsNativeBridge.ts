import {
  assertInitBridgeShape,
  KWS_INIT_SHAPE,
} from '../nativeBridge/initShapes';
import type { KwsInitBridgeOptions } from '../NativeSherpaOnnx';
import { encodeProviderRequest, sdkInitError } from '../provider';
import type { KwsInitializeOptions } from './types';

export type KwsDetectedPaths = {
  encoder?: string;
  decoder?: string;
  joiner?: string;
  tokens?: string;
  keywords?: string;
};

function buildKwsInitBridgeOptionsUnchecked(
  detectedPaths: KwsDetectedPaths,
  options: Pick<
    KwsInitializeOptions,
    | 'keywordsScore'
    | 'keywordsThreshold'
    | 'numTrailingBlanks'
    | 'maxActivePaths'
    | 'numThreads'
    | 'provider'
    | 'debug'
  >
): KwsInitBridgeOptions {
  // Pack keywords.txt for KeywordSpotter construction. Optional keywordsPath
  // is applied on spot via createStream (safe OOV reject) — see KNOWN_ISSUES.
  const required = {
    encoder: detectedPaths.encoder?.trim(),
    decoder: detectedPaths.decoder?.trim(),
    joiner: detectedPaths.joiner?.trim(),
    tokens: detectedPaths.tokens?.trim(),
    keywords: detectedPaths.keywords?.trim(),
  };
  const missing = Object.entries(required)
    .filter(([, value]) => !value)
    .map(([key]) => key);
  if (missing.length > 0) {
    throw sdkInitError(
      'KWS_INIT_FAILED',
      `Keyword spotting detected model is missing required paths: ${missing.join(
        ', '
      )}`,
      { attempts: [] }
    );
  }

  return {
    encoder: required.encoder!,
    decoder: required.decoder!,
    joiner: required.joiner!,
    tokens: required.tokens!,
    keywords: required.keywords!,
    // Only what the caller set crosses: the native defaults are applied once, in shared C++.
    ...(options.keywordsScore !== undefined
      ? { keywordsScore: options.keywordsScore }
      : {}),
    ...(options.keywordsThreshold !== undefined
      ? { keywordsThreshold: options.keywordsThreshold }
      : {}),
    ...(options.numTrailingBlanks !== undefined
      ? { numTrailingBlanks: options.numTrailingBlanks }
      : {}),
    ...(options.maxActivePaths !== undefined
      ? { maxActivePaths: options.maxActivePaths }
      : {}),
    ...(options.numThreads !== undefined
      ? { numThreads: options.numThreads }
      : {}),
    ...(options.provider !== undefined
      ? { provider: encodeProviderRequest(options.provider) }
      : {}),
    ...(options.debug !== undefined ? { debug: options.debug } : {}),
  };
}

export function buildKwsInitBridgeOptions(
  ...args: Parameters<typeof buildKwsInitBridgeOptionsUnchecked>
): ReturnType<typeof buildKwsInitBridgeOptionsUnchecked> {
  return assertInitBridgeShape(
    buildKwsInitBridgeOptionsUnchecked(...args),
    KWS_INIT_SHAPE,
    'KWS_INVALID_ARGUMENT',
    'KWS init'
  );
}
