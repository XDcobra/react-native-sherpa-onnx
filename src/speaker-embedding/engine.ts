import { SpeakerEmbeddingErrorCode } from './customConfig';
import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer/ids';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import { buildSpeakerEmbeddingInitBridgeOptions } from './speakerEmbeddingNativeBridge';
import type {
  SpeakerEmbeddingEngine,
  SpeakerEmbeddingExtractOptions,
  SpeakerEmbeddingExtractRange,
  SpeakerEmbeddingInitializeOptions,
} from './types';
import {
  runWithSpeakerEmbeddingCancel,
  speakerEmbeddingAbortError,
} from './cancel';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../providerBridge';

const nextSpeakerEmbeddingInstanceId =
  createInstanceIdFactory('speakerEmbedding');

function embeddingArrayToFloat32(values: number[]): Float32Array {
  const out = new Float32Array(values.length);
  for (let i = 0; i < values.length; i++) {
    out[i] = values[i]!;
  }
  return out;
}

/**
 * Create a standalone speaker-embedding extractor engine (no enrollment manager).
 * ONNX weights are shared process-wide with other SID/diarization acquires via
 * the C++ `SpeakerEmbeddingRunner` registry (same model/provider/threads/debug).
 * @throws {Error} `SPEAKER_EMBEDDING_INVALID_ARGUMENT` — custom model paths are incomplete or invalid.
 * @throws {Error} Native init failed (`Speaker embedding initialization failed` / `SPEAKER_EMBEDDING_INIT_FAILED`).
 */
export async function createSpeakerEmbeddingEngine(
  options: SpeakerEmbeddingInitializeOptions
): Promise<SpeakerEmbeddingEngine> {
  const instanceId = nextSpeakerEmbeddingInstanceId();
  const bridgeOptions = await buildSpeakerEmbeddingInitBridgeOptions(options);
  const init = await SherpaOnnx.initializeSpeakerEmbeddingExtractor(
    instanceId,
    bridgeOptions
  );

  if (!init.success) {
    const nativeError = typeof init.error === 'string' ? init.error.trim() : '';
    throw sdkInitError(
      'SPEAKER_EMBEDDING_INIT_FAILED',
      nativeError.length > 0
        ? `Speaker embedding initialization failed: ${nativeError}`
        : `Speaker embedding initialization failed for ${instanceId}`,
      init
    );
  }

  const dim = typeof init.dim === 'number' && init.dim > 0 ? init.dim : 0;
  if (dim <= 0) {
    await SherpaOnnx.destroySpeakerEmbeddingExtractor(instanceId);
    throw sdkInitError(
      'SPEAKER_EMBEDDING_INIT_FAILED',
      `Speaker embedding initialization failed for ${instanceId}: invalid dim`,
      init
    );
  }

  const lifecycle = createEngineLifecycle({
    destroyedCode: SpeakerEmbeddingErrorCode.DESTROYED,
    instanceId,
    label: 'Speaker embedding instance',
  });
  const guard = lifecycle.guard;

  return {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(init),
    providerAttempts: providerAttemptsOf(init),
    get dim() {
      return dim;
    },
    async extractFromOfflineAudio(
      audio: OfflineAudioBufferIdSource,
      range?: SpeakerEmbeddingExtractRange,
      extractOptions?: SpeakerEmbeddingExtractOptions
    ): Promise<Float32Array> {
      guard();
      const bufferId = resolvePipelineAudioBufferId(audio);
      const signal = extractOptions?.signal;
      if (signal?.aborted) throw speakerEmbeddingAbortError();

      let start: number | null = null;
      let end: number | null = null;
      if (range != null) {
        start = Math.max(0, Math.floor(range.startSample));
        end = Math.max(start, Math.floor(range.endSample));
      }

      if (signal == null) {
        // Every spec parameter is passed: Android's TurboModule refuses a call
        // that leaves out a trailing optional one.
        const result = await SherpaOnnx.computeSpeakerEmbeddingOffline(
          instanceId,
          bufferId,
          start,
          end,
          null
        );
        return embeddingArrayToFloat32(result.embedding ?? []);
      }

      return runWithSpeakerEmbeddingCancel(
        instanceId,
        signal,
        async (operationId) => {
          const result = await SherpaOnnx.computeSpeakerEmbeddingOffline(
            instanceId,
            bufferId,
            start,
            end,
            operationId
          );
          return embeddingArrayToFloat32(result.embedding ?? []);
        }
      );
    },
    destroy(): Promise<void> {
      return lifecycle.destroyOnce(async () => {
        await SherpaOnnx.destroySpeakerEmbeddingExtractor(instanceId);
      });
    },
  };
}
