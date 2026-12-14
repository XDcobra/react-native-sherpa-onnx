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
import { createStreamingPipelineCompletionPromise } from '../audiobuffer/streamingPipelineCompletion';
import {
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
} from '../audiobuffer/streamingPipelineControl';
import { resolvePipelineTextBufferId } from '../textbuffer';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

let streamingSttInstanceCounter = 0;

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
  const instanceId = `streaming_stt_${++streamingSttInstanceCounter}`;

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

  let destroyed = false;
  let activePipelineId: string | null = null;

  const guard = () => {
    if (destroyed) {
      throw sdkError(
        'STT_DESTROYED',
        `Streaming STT engine ${instanceId} has been destroyed; cannot call methods on it.`
      );
    }
  };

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

      if (activePipelineId) {
        const status = await SherpaOnnx.getStreamingPipelineStatus(
          activePipelineId
        );
        if (status.isRunning) {
          throw sdkError(
            SttErrorCode.PIPELINE_ALREADY_RUNNING,
            `STT pipeline already running for engine ${instanceId}`
          );
        }
      }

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
      activePipelineId = started.pipelineId;
      const completed = createStreamingPipelineCompletionPromise(
        started.pipelineId
      );

      completed.then(
        () => {
          if (activePipelineId === started.pipelineId) {
            activePipelineId = null;
          }
        },
        () => {
          if (activePipelineId === started.pipelineId) {
            activePipelineId = null;
          }
        }
      );

      const handle: SttPipelineHandle = {
        instanceId,
        get pipelineId() {
          return started.pipelineId;
        },
        completed,
        async stop(): Promise<void> {
          await runStreamingPipelineStop(started.pipelineId, () =>
            SherpaOnnx.stopStreamingPipeline(started.pipelineId)
          );
          if (activePipelineId === started.pipelineId) {
            activePipelineId = null;
          }
        },
        async flush(): Promise<void> {
          if (typeof __DEV__ !== 'undefined' && __DEV__) {
            console.warn('[SherpaOnnx:SttPipeline] flush', {
              pipelineId: started.pipelineId,
            });
          }
          await runStreamingPipelineFlush(started.pipelineId, () =>
            SherpaOnnx.flushStreamingPipeline(started.pipelineId)
          );
        },
        async reset(): Promise<void> {
          await runStreamingPipelineControl(started.pipelineId, () =>
            SherpaOnnx.resetStreamingPipeline(started.pipelineId)
          );
        },
        async getStatus() {
          return SherpaOnnx.getStreamingPipelineStatus(started.pipelineId);
        },
      };

      return handle;
    },

    async destroy(): Promise<void> {
      if (destroyed) return;
      destroyed = true;

      if (activePipelineId) {
        try {
          await SherpaOnnx.stopStreamingPipeline(activePipelineId);
        } catch {
          // Ignore teardown race if already removed.
        }
        activePipelineId = null;
      }

      await SherpaOnnx.destroyStreamingStt(instanceId);
    },
  };

  return engine;
}
