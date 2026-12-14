import { createEngineLifecycle } from '../engine/engineLifecycle';
import SherpaOnnx from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import type { LiveTextBufferIdSource } from '../textbuffer/types';
import { buildAudioTaggingInitBridgeOptions } from './audioTaggingNativeBridge';
import { isLiveAudioSource, isLiveTextSource, tagLiveOverload } from './live';
import {
  normalizeAudioTaggingNativeResult,
  runOfflineAudioTaggingSegmentation,
} from './orchestrate';
import type { AudioTaggingPipelineHandle } from './streamingTypes';
import {
  AudioTaggingErrorCode,
  type AudioTaggingEngine,
  type AudioTaggingInitializeOptions,
  type AudioTaggingLivePipelineOptions,
  type AudioTaggingResult,
  type AudioTaggingTagOptions,
  type SegmentedAudioTaggingResult,
} from './types';
import { sdkError } from '../sdkError';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

let instanceCounter = 0;

/**
 * Create an audio-tagging engine. Call `destroy()` when finished.
 * @throws {Error} `AUDIO_TAGGING_INVALID_ARGUMENT` — options, `modelSource`, or custom paths are invalid.
 * @throws {Error} `AUDIO_TAGGING_INIT_FAILED` — JS wrap of a failed native init result.
 * @throws {Error} Native reject `AUDIO_TAGGING_INIT_FAILED`.
 */
export async function createAudioTagging(
  options: AudioTaggingInitializeOptions
): Promise<AudioTaggingEngine> {
  if (options == null || typeof options !== 'object') {
    throw sdkError(
      AudioTaggingErrorCode.INVALID_ARGUMENT,
      `options must be an object`
    );
  }

  if (options.initMode === 'custom') {
    if (options.customConfig == null) {
      throw sdkError(
        AudioTaggingErrorCode.INVALID_ARGUMENT,
        `custom init requires customConfig`
      );
    }
  } else if (
    (options as { modelSource?: unknown }).modelSource == null &&
    (options as { customConfig?: unknown }).customConfig == null
  ) {
    throw sdkError(
      AudioTaggingErrorCode.INVALID_ARGUMENT,
      `modelSource or customConfig is required`
    );
  }

  const bridgeOptions = await buildAudioTaggingInitBridgeOptions(options);
  const instanceId = `audio_tagging_${++instanceCounter}_${Date.now()}`;

  const initResult = await SherpaOnnx.initializeAudioTagging(
    instanceId,
    bridgeOptions
  );
  if (!initResult.success) {
    throw sdkInitError(
      AudioTaggingErrorCode.INIT_FAILED,
      `${initResult.error ?? 'Failed to initialize audio tagging'}`,
      initResult
    );
  }

  const lifecycle = createEngineLifecycle({
    destroyedCode: AudioTaggingErrorCode.DESTROYED,
    instanceId,
    label: 'Audio tagging engine instance',
  });
  const guard = lifecycle.guard;

  const tagImpl = async (
    audioOrLive: OfflineAudioBufferIdSource | LiveAudioBufferIdSource,
    second?:
      | AudioTaggingTagOptions
      | LiveTextBufferIdSource
      | AudioTaggingLivePipelineOptions,
    third?: AudioTaggingLivePipelineOptions
  ): Promise<
    | AudioTaggingResult
    | SegmentedAudioTaggingResult
    | AudioTaggingPipelineHandle
  > => {
    guard();
    if (audioOrLive == null) {
      throw sdkError(
        AudioTaggingErrorCode.INVALID_ARGUMENT,
        `audio buffer is required`
      );
    }

    // Mode 3: tag(liveAudio, liveText, options)
    if (isLiveAudioSource(audioOrLive) && isLiveTextSource(second)) {
      if (third == null || typeof third !== 'object') {
        throw sdkError(
          AudioTaggingErrorCode.INVALID_ARGUMENT,
          `live tag requires options with segmentation`
        );
      }
      return lifecycle.trackPipeline(
        await tagLiveOverload(
          instanceId,
          audioOrLive,
          second,
          third as AudioTaggingLivePipelineOptions
        )
      );
    }

    if (isLiveAudioSource(audioOrLive)) {
      throw sdkError(
        AudioTaggingErrorCode.INVALID_ARGUMENT,
        `tag(liveAudio, …) requires (liveAudio, liveText, options).`
      );
    }

    const tagOptions =
      second != null && typeof second === 'object' && !isLiveTextSource(second)
        ? (second as AudioTaggingTagOptions)
        : undefined;

    if (tagOptions?.segmentation?.mode === 'manual') {
      throw sdkError(
        AudioTaggingErrorCode.INVALID_ARGUMENT,
        `audio tagging does not support segmentation.mode=manual`
      );
    }

    if (tagOptions?.segmentation?.mode === 'auto') {
      return runOfflineAudioTaggingSegmentation(
        instanceId,
        audioOrLive,
        tagOptions
      );
    }

    let audioBufferId: string;
    try {
      audioBufferId = resolvePipelineAudioBufferId(audioOrLive);
    } catch (e: any) {
      throw sdkError(
        AudioTaggingErrorCode.INVALID_ARGUMENT,
        `${e?.message ?? String(e)}`
      );
    }

    if (
      typeof audioBufferId !== 'string' ||
      !audioBufferId.startsWith('off_')
    ) {
      throw sdkError(
        AudioTaggingErrorCode.INVALID_ARGUMENT,
        `expected an offline audio buffer (off_...), got ${String(
          audioBufferId
        )}`
      );
    }

    const topK =
      tagOptions?.topK !== undefined && Number.isFinite(tagOptions.topK)
        ? tagOptions.topK
        : null;

    throwIfOrchestrationAborted(tagOptions?.signal);
    const res = await SherpaOnnx.tagAudioOffline(
      instanceId,
      audioBufferId,
      topK,
      null,
      null
    );

    return normalizeAudioTaggingNativeResult(res, topK ?? 5);
  };

  return {
    get instanceId() {
      return instanceId;
    },
    executionProvider: executionProviderOf(initResult),
    providerAttempts: providerAttemptsOf(initResult),

    tag: tagImpl as AudioTaggingEngine['tag'],

    destroy(): Promise<void> {
      return lifecycle.destroyOnce(async () => {
        await SherpaOnnx.destroyAudioTagging(instanceId);
      });
    },
  };
}
