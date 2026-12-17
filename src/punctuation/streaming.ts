import { PunctuationErrorCode } from './customConfig';
import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import { createLivePipelineHandle } from '../livePipeline/pipelineHandle';
import SherpaOnnx from '../NativeSherpaOnnx';
import { attachSegmentationEngine, detachSegmentationEngine } from '../segment';
import { validateSegmentationConfig } from '../segment/validation';
import { getPipelineTextBufferInfo } from '../textbuffer';
import { resolvePipelineTextBufferId } from '../textbuffer/ids';
import { resolveFileSource } from '../detect/resolveModelInput';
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
} from '../providerBridge';

const nextStreamingPunctuationInstanceId = createInstanceIdFactory('punc_on');

/**
 * Create an online punctuation engine. Call `destroy()` when finished.
 * @throws {Error} `PUNCTUATION_INVALID_ARGUMENT` — custom paths are invalid, or the pack is not an online cnn_bilstm.
 * @throws {Error} Native init failed (`Streaming punctuation initialization failed` / `PUNCTUATION_INIT_FAILED`).
 */
export async function createStreamingPunctuation(
  options: StreamingPunctuationInitializeOptions
): Promise<StreamingPunctuationEngine> {
  const instanceId = nextStreamingPunctuationInstanceId();
  if (options.initMode !== 'custom') {
    const resolvedPath = await resolveFileSource(options.modelSource, 'dir');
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

  const lifecycle = createEngineLifecycle({
    destroyedCode: PunctuationErrorCode.DESTROYED,
    instanceId,
    label: 'Streaming punctuation instance',
  });
  const guard = lifecycle.guard;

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
        return lifecycle.trackPipeline(
          createLivePipelineHandle({
            instanceId,
            pipelineId: raw.pipelineId,
            attachedEngineId: attachedSegmentationEngineId,
          })
        );
      } catch (err) {
        if (attachedSegmentationEngineId) {
          await detachSegmentationEngine(attachedSegmentationEngineId, {
            flushFinal: false,
          }).catch(() => undefined);
        }
        throw err;
      }
    },
    destroy(): Promise<void> {
      return lifecycle.destroyOnce(async () => {
        await SherpaOnnx.destroyStreamingPunctuation(instanceId);
      });
    },
  };
}

export type {
  StreamingPunctuationEngine,
  PunctuationPipelineHandle,
} from './streamingTypes';
