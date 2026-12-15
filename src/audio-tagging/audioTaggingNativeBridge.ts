import { AUDIO_TAGGING_INIT_SHAPE } from '../nativeBridge/initShapes';
import { buildAutoCustomInitBridgeOptions } from '../nativeBridge/initBridge';
import type { AudioTaggingInitializeOptions } from './types';
import type { AudioTaggingInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveAudioTaggingCustomConfigPaths } from './customConfig';

export type { AudioTaggingInitBridgeOptions };

export async function buildAudioTaggingInitBridgeOptions(
  options: AudioTaggingInitializeOptions
): Promise<AudioTaggingInitBridgeOptions> {
  return buildAutoCustomInitBridgeOptions<
    AudioTaggingInitializeOptions,
    AudioTaggingInitBridgeOptions
  >(options, {
    resolveCustomPaths: resolveAudioTaggingCustomConfigPaths,
    featureFields: options.topK !== undefined ? { topK: options.topK } : {},
    shape: AUDIO_TAGGING_INIT_SHAPE,
    errorCode: 'AUDIO_TAGGING_INVALID_ARGUMENT',
    label: 'audio tagging init',
  });
}
