import { SPEAKER_EMBEDDING_INIT_SHAPE } from '../nativeBridge/initShapes';
import { buildAutoCustomInitBridgeOptions } from '../nativeBridge/initBridge';
import type { SpeakerEmbeddingInitializeOptions } from './types';
import type { SpeakerEmbeddingInitBridgeOptions } from '../nativeBridge/initBridgeTypes';
import { resolveSpeakerEmbeddingCustomConfigPaths } from './customConfig';

export type { SpeakerEmbeddingInitBridgeOptions };

export async function buildSpeakerEmbeddingInitBridgeOptions(
  options: SpeakerEmbeddingInitializeOptions
): Promise<SpeakerEmbeddingInitBridgeOptions> {
  return buildAutoCustomInitBridgeOptions<
    SpeakerEmbeddingInitializeOptions,
    SpeakerEmbeddingInitBridgeOptions
  >(options, {
    resolveCustomPaths: resolveSpeakerEmbeddingCustomConfigPaths,
    shape: SPEAKER_EMBEDDING_INIT_SHAPE,
    errorCode: 'SPEAKER_EMBEDDING_INVALID_ARGUMENT',
    label: 'speaker embedding init',
  });
}

/** Cache key identity derived from resolved bridge options. */
export function speakerEmbeddingEngineCacheKeyFromBridgeOptions(
  bridgeOptions: SpeakerEmbeddingInitBridgeOptions
): string {
  const modelKey =
    bridgeOptions.initMode === 'custom'
      ? String(
          (bridgeOptions.modelPaths as { model?: string } | undefined)?.model ??
            ''
        )
      : String(bridgeOptions.modelDir ?? '');
  return JSON.stringify({
    modelKey,
    provider: bridgeOptions.provider ?? 'cpu',
    numThreads: bridgeOptions.numThreads ?? 1,
  });
}
