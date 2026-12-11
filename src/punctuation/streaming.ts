import SherpaOnnx from '../NativeSherpaOnnx';
import { createStreamingPipelineCompletionPromise } from '../audiobuffer/streamingPipelineCompletion';
import {
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
  markPipelineCompletionHandled,
} from '../audiobuffer/streamingPipelineControl';
import type { StreamingPipelineStatus } from '../audiobuffer/streamingPipelineTypes';
import { attachSegmentationEngine, detachSegmentationEngine } from '../segment';
import { validateSegmentationConfig } from '../segment/validation';
import {
  getPipelineTextBufferInfo,
  resolvePipelineTextBufferId,
} from '../textbuffer';
import { resolveFileSourceForModelInit } from '../detect/resolveModelInput';
import { createStreamingPunctuationConfig } from './detect';
import { resolveTextInputNormalization } from './textInputNormalization';
import { buildStreamingPunctuationInitBridgeOptions } from './punctuationNativeBridge';
import type {
  PunctuationPipelineHandle,
  StreamingPunctuationEngine,
  StreamingPunctuationInitializeOptions,
  StreamingPunctuationOptions,
} from './streamingTypes';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

let streamingPunctuationInstanceCounter = 0;

function createPunctuationPipelineHandle(
  instanceId: string,
  pipelineId: string,
  attachedSegmentationEngineId?: string
): PunctuationPipelineHandle {
  let detached = false;
  const detachIfNeeded = async () => {
    if (!attachedSegmentationEngineId || detached) return;
    detached = true;
    try {
      await detachSegmentationEngine(attachedSegmentationEngineId, {
        flushFinal: true,
      });
    } catch {
      // Best-effort cleanup; pipeline completion remains authoritative.
    }
  };

  const completed = markPipelineCompletionHandled(
    createStreamingPipelineCompletionPromise(pipelineId).finally(detachIfNeeded)
  );

  return {
    instanceId,
    get pipelineId() {
      return pipelineId;
    },
    completed,
    async stop(): Promise<void> {
      try {
        await runStreamingPipelineStop(pipelineId, () =>
          SherpaOnnx.stopStreamingPipeline(pipelineId)
        );
      } finally {
        await detachIfNeeded();
      }
    },
    async flush(): Promise<void> {
      await runStreamingPipelineFlush(pipelineId, () =>
        SherpaOnnx.flushStreamingPipeline(pipelineId)
      );
    },
    async reset(): Promise<void> {
      await runStreamingPipelineControl(pipelineId, () =>
        SherpaOnnx.resetStreamingPipeline(pipelineId)
      );
    },
    async getStatus(): Promise<StreamingPipelineStatus> {
      return SherpaOnnx.getStreamingPipelineStatus(pipelineId);
    },
  };
}

/**
 * Create an online punctuation engine. Call `destroy()` when finished.
 * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — custom paths are invalid, or the pack is not an online cnn_bilstm.
 * @throws {Error} Native init failed (`Streaming punctuation initialization failed` / `PUNCTUATION_INIT_FAILED`).
 */
export async function createStreamingPunctuation(
  options: StreamingPunctuationInitializeOptions
): Promise<StreamingPunctuationEngine> {
  const instanceId = `punc_on_${++streamingPunctuationInstanceCounter}`;
  if (options.initMode !== 'custom') {
    const resolvedPath = await resolveFileSourceForModelInit(
      options.modelSource
    );
    await createStreamingPunctuationConfig(resolvedPath, {
      modelType: options.modelType ?? 'auto',
    });
  }
  const bridgeOptions = await buildStreamingPunctuationInitBridgeOptions(
    options
  );
  const result = await SherpaOnnx.initializeStreamingPunctuation(
    instanceId,
    bridgeOptions
  );

  if (!result.success) {
    const nativeError =
      typeof result.error === 'string' ? result.error.trim() : '';
    throw sdkInitError(
      'PUNCTUATION_INIT_FAILED',
      nativeError.length > 0
        ? `Streaming punctuation initialization failed: ${nativeError}`
        : `Streaming punctuation initialization failed for ${instanceId}`,
      result
    );
  }

  let destroyed = false;
  const guard = () => {
    if (destroyed) {
      throw sdkError(
        'PUNCTUATION_DESTROYED',
        `Streaming punctuation instance ${instanceId} has been destroyed; cannot call methods on it.`
      );
    }
  };

  return {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(result),
    providerAttempts: providerAttemptsOf(result),
    async punctuate(
      textIn,
      textOut,
      punctuateOptions?: StreamingPunctuationOptions
    ): Promise<PunctuationPipelineHandle> {
      guard();

      const inputId = resolvePipelineTextBufferId(textIn);
      const outputId = resolvePipelineTextBufferId(textOut);
      const inputInfo = await getPipelineTextBufferInfo(inputId);
      const outputInfo = await getPipelineTextBufferInfo(outputId);
      if (inputInfo.kind !== 'liveTextBuffer') {
        throw sdkError(
          'PUNCTUATION_INVALID_ARGUMENT',
          'streaming punctuation input buffer must be txt_live_*'
        );
      }
      if (outputInfo.kind !== 'liveTextBuffer') {
        throw sdkError(
          'PUNCTUATION_INVALID_ARGUMENT',
          'streaming punctuation output buffer must be txt_live_*'
        );
      }

      const segmentation = validateSegmentationConfig({
        mode: punctuateOptions?.segmentation?.mode,
        policy: punctuateOptions?.segmentation?.policy,
        featureName: 'streaming punctuation',
        domain: 'text',
        supportsManual: true,
        defaultPolicy: {
          evaluator: 'text_punctuation_assisted',
          punctuationInstanceId: instanceId,
          sentenceBoundary: true,
          maxLengthChars: 500,
        },
      });

      let attachedSegmentationEngineId: string | undefined;
      if (segmentation.mode === 'auto') {
        const attached = await attachSegmentationEngine(inputId, {
          policy: segmentation.policy,
        });
        attachedSegmentationEngineId = attached.engineId;
      }

      const textInputNormalization = resolveTextInputNormalization(
        'streaming',
        punctuateOptions?.textInputNormalization
      );

      try {
        const raw = await SherpaOnnx.startStreamingPunctuationPipeline(
          instanceId,
          inputId,
          outputId,
          textInputNormalization
        );
        return createPunctuationPipelineHandle(
          instanceId,
          raw.pipelineId,
          attachedSegmentationEngineId
        );
      } catch (err) {
        if (attachedSegmentationEngineId) {
          await detachSegmentationEngine(attachedSegmentationEngineId, {
            flushFinal: true,
          }).catch(() => undefined);
        }
        throw err;
      }
    },
    async destroy(): Promise<void> {
      if (destroyed) return;
      destroyed = true;
      await SherpaOnnx.destroyStreamingPunctuation(instanceId);
    },
  };
}

export type {
  StreamingPunctuationEngine,
  PunctuationPipelineHandle,
} from './streamingTypes';
