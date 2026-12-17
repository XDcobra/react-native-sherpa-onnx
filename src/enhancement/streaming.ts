import { EnhancementErrorCode } from './customConfig';
import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import { createLivePipelineHandle } from '../livePipeline/pipelineHandle';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer/ids';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import { attachSegmentationEngine, detachSegmentationEngine } from '../segment';
import { validateSegmentationConfig } from '../segment/validation';
import { applyVoiceSampleAfterCreate } from './applyVoiceSampleAfterCreate';
import { buildEnhancementInitBridgeOptions } from './enhancementNativeBridge';
import {
  resolveEnhancementEngineModelType,
  voiceSampleFromInitOptions,
  type EnhancementModelType,
} from './types';
import type {
  EnhancementPipelineHandle,
  StreamingEnhancementEngineForInit,
  StreamingEnhancementEnhanceOptions,
} from './streamingTypes';
import type { EnhancementInitializeOptions } from './types';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../providerBridge';

const nextStreamingEnhancementInstanceId = createInstanceIdFactory(
  'streaming_enhancement'
);

/**
 * Create an online speech-enhancement engine. Call `destroy()` when finished.
 * Optional `voiceSample` is applied after Create via `setVoiceSample` when
 * `modelType` is `'voxlock'`. Failure unloads the instance and rethrows.
 * Returns `StreamingEnhancementEngineOf<T>` when `modelType` is a concrete family.
 * @throws {Error} `ENHANCEMENT_INVALID_ARGUMENT` — folder detection found a model incompatible with streaming, custom paths are invalid, or `voiceSample` is too short.
 * @throws {Error} Native init failed (`Streaming enhancement initialization failed` / `ENHANCEMENT_INIT_FAILED`).
 */
export async function createStreamingEnhancement<
  O extends EnhancementInitializeOptions
>(options: O): Promise<StreamingEnhancementEngineForInit<O>> {
  const instanceId = nextStreamingEnhancementInstanceId();
  const bridgeOptions = await buildEnhancementInitBridgeOptions(options);
  const result = await SherpaOnnx.initializeStreamingEnhancement(
    instanceId,
    bridgeOptions
  );

  if (!result.success) {
    const nativeError =
      typeof result.error === 'string' ? result.error.trim() : '';
    throw sdkInitError(
      'ENHANCEMENT_INIT_FAILED',
      nativeError.length > 0
        ? `Streaming enhancement initialization failed: ${nativeError}`
        : `Streaming enhancement initialization failed for ${instanceId}`,
      result
    );
  }

  await applyVoiceSampleAfterCreate({
    instanceId,
    voiceSample: voiceSampleFromInitOptions(options),
    unload: () => SherpaOnnx.destroyStreamingEnhancement(instanceId),
  });

  const modelType = resolveEnhancementEngineModelType(
    options,
    result.modelType
  );

  const lifecycle = createEngineLifecycle({
    destroyedCode: EnhancementErrorCode.DESTROYED,
    instanceId,
    label: 'Streaming enhancement instance',
  });
  const guard = lifecycle.guard;

  return {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(result),
    providerAttempts: providerAttemptsOf(result),
    get modelType() {
      return modelType;
    },

    async getSampleRate(): Promise<number> {
      guard();
      return SherpaOnnx.getEnhancementSampleRate(instanceId);
    },

    async getFrameShiftInSamples(): Promise<number> {
      guard();
      return Number(result.frameShiftInSamples ?? 0);
    },

    ...(modelType === 'voxlock'
      ? {
          async setVoiceSample(
            buffer: OfflineAudioBufferIdSource
          ): Promise<void> {
            guard();
            const bufferId = resolvePipelineAudioBufferId(buffer);
            await SherpaOnnx.enhancementSetVoiceSample(instanceId, bufferId);
          },
        }
      : {}),

    destroy(): Promise<void> {
      return lifecycle.destroyOnce(async () => {
        await SherpaOnnx.destroyStreamingEnhancement(instanceId);
      });
    },

    async enhance(
      inputBufferId: string,
      outputBufferId: string,
      enhanceOptions?: StreamingEnhancementEnhanceOptions
    ): Promise<EnhancementPipelineHandle> {
      guard();

      const normalizedInputId = resolvePipelineAudioBufferId(inputBufferId);
      if (!normalizedInputId.startsWith('live_')) {
        throw sdkError(
          'ENHANCEMENT_INVALID_ARGUMENT',
          'streaming enhancement input buffer must be live_*'
        );
      }

      const normalizedOutputId = resolvePipelineAudioBufferId(outputBufferId);
      if (!normalizedOutputId.startsWith('live_')) {
        throw sdkError(
          'ENHANCEMENT_INVALID_ARGUMENT',
          'streaming enhancement output buffer must be live_*'
        );
      }

      const segmentation = validateSegmentationConfig({
        mode: enhanceOptions?.segmentation?.mode,
        policy: enhanceOptions?.segmentation?.policy,
        featureName: 'streaming enhancement',
        domain: 'speech',
        supportsManual: true,
        defaultPolicy: {
          evaluator: 'continuous_frames',
          checkpointIntervalMs: 1000,
        },
        supportedEvaluators: ['continuous_frames'],
        errorCode: 'ENHANCEMENT_INVALID_SEGMENTATION',
      });

      let attachedSegmentationEngineId: string | undefined;
      if (segmentation.mode === 'auto') {
        const attached = await attachSegmentationEngine(normalizedInputId, {
          policy: segmentation.policy,
        });
        attachedSegmentationEngineId = attached.engineId;
      }

      try {
        const raw = await SherpaOnnx.startEnhancementPipeline(
          instanceId,
          normalizedInputId,
          normalizedOutputId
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
  } as StreamingEnhancementEngineForInit<O>;
}

export type {
  StreamingEnhancementEngine,
  EnhancementPipelineHandle,
} from './streamingTypes';
export type { EnhancementModelType };
