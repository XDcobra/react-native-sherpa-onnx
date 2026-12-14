import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import {
  createLivePipelineHandle,
  assertNoActivePipeline,
} from '../livePipeline/pipelineHandle';
import { SttErrorCode } from './types';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { buildStreamingSttInitBridgeOptions } from './sttNativeBridge';
import type {
  StreamingSttConcreteModelType,
  StreamingSttEngine,
  StreamingSttInitializeOptions,
  SttPipelineHandle,
} from './streamingTypes';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { resolvePipelineTextBufferId } from '../textbuffer';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

const nextStreamingSttInstanceId = createInstanceIdFactory('streaming_stt');

function logSttPipelineStart(args: {
  pipelineId: string;
  chunkSize: number | undefined;
  audioInLiveBufferId: string;
  textOutLiveBufferId: string;
}): void {
  if (typeof __DEV__ === 'undefined' || !__DEV__) {
    return;
  }
  console.warn('[SherpaOnnx:SttPipeline] transcribe started', {
    pipelineId: args.pipelineId,
    chunkSize:
      args.chunkSize === undefined ? '(native default)' : args.chunkSize,
    audioInLiveBufferId: args.audioInLiveBufferId,
    textOutLiveBufferId: args.textOutLiveBufferId,
  });
}

/**
 * Normalize a raw detected model type string to an {@link StreamingSttConcreteModelType}.
 * Used internally by `createStreamingStt` for auto-detection.
 */
function normalizeToOnlineType(
  detectedType: string | undefined
): StreamingSttConcreteModelType {
  const t = detectedType ?? '';
  switch (t) {
    case 'transducer':
      return 'transducer';
    case 'nemo_transducer':
      // NeMo/Nemotron streaming transducers use OnlineTransducer + NeMo impl (decoder outputs > 1).
      return 'nemo_transducer';
    case 'paraformer':
      return 'paraformer';
    case 'nemo_ctc':
      return 'nemo_ctc';
    case 'zipformer_ctc':
    case 'ctc':
      return 'zipformer2_ctc';
    case 'tone_ctc':
      return 'tone_ctc';
    default:
      throw sdkInitError(
        'STT_INIT_FAILED',
        `Model type "${t}" is not supported for streaming STT. Use createStt() for offline recognition, or pass a supported modelType: transducer, nemo_transducer, paraformer, zipformer2_ctc, nemo_ctc, tone_ctc.`,
        { attempts: [] }
      );
  }
}

/**
 * Create an online (streaming) STT engine. Call `destroy()` when finished.
 * @throws {Error} `STT_INVALID_ARGUMENT` — custom model paths are incomplete or invalid.
 * @throws {Error} Native init failed (`Streaming STT initialization failed` / `STT_INIT_FAILED`).
 */
export async function createStreamingStt(
  options: StreamingSttInitializeOptions
): Promise<StreamingSttEngine> {
  const instanceId = nextStreamingSttInstanceId();

  let effectiveModelType: StreamingSttConcreteModelType;
  if (options.initMode === 'custom') {
    effectiveModelType = normalizeToOnlineType(options.modelType);
  } else if (options.modelType === 'auto' || options.modelType === undefined) {
    const resolvedPath = await resolveFileSourceForModelInit(
      options.modelSource
    );
    const detectResult = await SherpaOnnx.detectSttModel(
      resolvedPath,
      null,
      undefined,
      options.quantization ?? null,
      undefined
    );
    if (!detectResult.success) {
      const errMsg =
        'error' in detectResult &&
        typeof (detectResult as { error?: string }).error === 'string'
          ? (detectResult as { error: string }).error
          : 'Unknown error';
      throw sdkInitError(
        'STT_INIT_FAILED',
        `Streaming STT auto-detection failed for ${resolvedPath}. ${errMsg}`,
        { attempts: [] }
      );
    }
    effectiveModelType = normalizeToOnlineType(detectResult.modelType);
  } else {
    effectiveModelType = normalizeToOnlineType(options.modelType);
  }

  const bridgeOptions = await buildStreamingSttInitBridgeOptions(
    options,
    effectiveModelType
  );

  const result = await SherpaOnnx.initializeStreamingStt(
    instanceId,
    bridgeOptions
  );

  if (!result.success) {
    const nativeError =
      typeof result.error === 'string' ? result.error.trim() : '';
    throw sdkInitError(
      'STT_INIT_FAILED',
      nativeError.length > 0
        ? `Streaming STT initialization failed: ${nativeError}`
        : `Streaming STT initialization failed for ${instanceId}`,
      result
    );
  }

  const lifecycle = createEngineLifecycle({
    destroyedCode: SttErrorCode.DESTROYED,
    instanceId,
    label: 'Streaming STT engine',
  });
  const guard = lifecycle.guard;

  const engine: StreamingSttEngine = {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(result),
    providerAttempts: providerAttemptsOf(result),

    async transcribe(
      audioIn,
      textOut,
      pipelineOptions
    ): Promise<SttPipelineHandle> {
      guard();

      await assertNoActivePipeline({
        code: SttErrorCode.PIPELINE_ALREADY_RUNNING,
        instanceId,
        activePipelineId: lifecycle.activePipelineId,
        label: 'STT',
      });

      const audioInLiveBufferId = resolvePipelineAudioBufferId(audioIn);
      const textOutLiveBufferId = resolvePipelineTextBufferId(textOut);

      const started = await SherpaOnnx.startSttPipeline(
        instanceId,
        audioInLiveBufferId,
        textOutLiveBufferId,
        pipelineOptions?.chunkSize
      );
      logSttPipelineStart({
        pipelineId: started.pipelineId,
        chunkSize: pipelineOptions?.chunkSize,
        audioInLiveBufferId,
        textOutLiveBufferId,
      });
      const pipelineId = started.pipelineId;
      return lifecycle.trackPipeline(
        createLivePipelineHandle({
          instanceId,
          pipelineId,
          beforeFlush: () => {
            if (typeof __DEV__ !== 'undefined' && __DEV__) {
              console.warn('[SherpaOnnx:SttPipeline] flush', { pipelineId });
            }
          },
        })
      );
    },

    destroy(): Promise<void> {
      return lifecycle.destroyOnce(() =>
        SherpaOnnx.destroyStreamingStt(instanceId)
      );
    },
  };

  return engine;
}
