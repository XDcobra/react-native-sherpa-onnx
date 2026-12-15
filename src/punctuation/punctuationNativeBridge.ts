import { PUNCTUATION_INIT_SHAPE } from '../nativeBridge/initShapes';
import { buildAutoCustomInitBridgeOptions } from '../nativeBridge/initBridge';
import type { PunctuationInitializeOptions } from './types';
import type { StreamingPunctuationInitializeOptions } from './streamingTypes';
import type { PunctuationInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import {
  resolvePunctuationCustomConfigPaths,
  resolveStreamingPunctuationCustomConfigPaths,
} from './customConfig';

export type { PunctuationInitBridgeOptions };

export async function buildPunctuationInitBridgeOptions(
  options: PunctuationInitializeOptions
): Promise<PunctuationInitBridgeOptions> {
  return buildAutoCustomInitBridgeOptions<
    PunctuationInitializeOptions,
    PunctuationInitBridgeOptions
  >(options, {
    resolveCustomPaths: resolvePunctuationCustomConfigPaths,
    shape: PUNCTUATION_INIT_SHAPE,
    errorCode: 'PUNCTUATION_INVALID_ARGUMENT',
    label: 'punctuation init',
  });
}

export async function buildStreamingPunctuationInitBridgeOptions(
  options: StreamingPunctuationInitializeOptions
): Promise<PunctuationInitBridgeOptions> {
  return buildAutoCustomInitBridgeOptions<
    StreamingPunctuationInitializeOptions,
    PunctuationInitBridgeOptions
  >(options, {
    resolveCustomPaths: resolveStreamingPunctuationCustomConfigPaths,
    shape: PUNCTUATION_INIT_SHAPE,
    errorCode: 'PUNCTUATION_INVALID_ARGUMENT',
    label: 'streaming punctuation init',
  });
}
