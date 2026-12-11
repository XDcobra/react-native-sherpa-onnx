import SherpaOnnx from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { resolvePipelineSegmentBufferId } from '../segmentbuffer';
import { createStreamingPipelineCompletionPromise } from '../audiobuffer/streamingPipelineCompletion';
import {
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
} from '../audiobuffer/streamingPipelineControl';
import type { StreamingPipelineStatus } from '../audiobuffer/streamingPipelineTypes';
import {
  assertDiarizationCustomConfig,
  resolveDiarizationCustomConfigPaths,
} from './customConfig';
import { detectDiarizationModel } from './detectDiarizationModel';
import { diarizationSpansToUs } from './spans';
import { DiarizationErrorCode } from './types';
import { sdkError, sdkRunError } from '../sdkError';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import type {
  DiarizationPipelineHandle,
  StreamingDiarizationEngine,
  StreamingDiarizationFeedOptions,
  StreamingDiarizationInitializeOptions,
  StreamingDiarizationOptions,
} from './streamingTypes';
import type {
  LiveAudioBufferIdSource,
  OfflineAudioBufferIdSource,
} from '../audiobuffer/types';
import type { LiveSegmentBufferIdSource } from '../segmentbuffer/types';
import {
  encodeProviderRequest,
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

let streamingDiarizationInstanceCounter = 0;

/** A native result's code when it is one of this module's, else `fallback`. */
function diarizationCode(code: unknown, fallback: string): string {
  return typeof code === 'string' && code.startsWith('DIARIZATION_')
    ? code
    : fallback;
}

function createDiarizationPipelineHandle(
  instanceId: string,
  pipelineId: string
): DiarizationPipelineHandle {
  const completed = createStreamingPipelineCompletionPromise(pipelineId);

  return {
    instanceId,
    get pipelineId() {
      return pipelineId;
    },
    completed,
    async stop(): Promise<void> {
      await runStreamingPipelineStop(pipelineId, () =>
        SherpaOnnx.stopStreamingPipeline(pipelineId)
      );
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
 * Create an online speaker-diarization engine. Call `destroy()` when finished.
 * @throws {Error} `DIARIZATION_INVALID_ARGUMENT` — custom model paths are incomplete or invalid, or the model is an offline one.
 * @throws {Error} `DIARIZATION_INIT_FAILED` — the model path could not be resolved or native init failed.
 */
export async function createStreamingDiarization(
  options: StreamingDiarizationInitializeOptions
): Promise<StreamingDiarizationEngine> {
  const instanceId = `diar_stream_${++streamingDiarizationInstanceCounter}`;

  let modelPath: string;
  let metadataPath: string | undefined;

  if (options.initMode === 'custom') {
    assertDiarizationCustomConfig(
      options.customConfig as unknown as Record<string, unknown>
    );
    const resolvedPaths = await resolveDiarizationCustomConfigPaths(
      options.modelType,
      options.customConfig
    );
    if (!resolvedPaths.model) {
      throw sdkError(
        DiarizationErrorCode.INVALID_ARGUMENT,
        'Custom config missing required model path'
      );
    }
    modelPath = resolvedPaths.model;
    metadataPath = resolvedPaths.metadata;
  } else {
    const detected = await detectDiarizationModel(options.modelSource, {
      modelType: options.modelType ?? 'auto',
      quantization: options.quantization,
    });

    if (!detected.isStreaming) {
      throw sdkError(
        DiarizationErrorCode.INVALID_ARGUMENT,
        'Detected model is an offline diarization model. Use createDiarization for offline diarization.'
      );
    }
    if (!detected.paths || !detected.paths.model) {
      throw sdkInitError(
        DiarizationErrorCode.INIT_FAILED,
        'Failed to resolve streaming diarization model path'
      );
    }
    modelPath = detected.paths.model;
    metadataPath = detected.paths.metadata;
  }

  const initResult = await SherpaOnnx.initializeStreamingDiarization(
    instanceId,
    {
      model: modelPath,
      metadata: metadataPath,
      numThreads: options.numThreads ?? 1,
      provider: encodeProviderRequest(options.provider),
      debug: options.debug ?? false,
      onset: options.onset ?? 0.5,
      offset: options.offset ?? 0.5,
      padOnsetUs: options.padOnsetUs ?? 0,
      padOffsetUs: options.padOffsetUs ?? 0,
      minDurationOnMs: options.minDurationOnMs ?? 0,
      minDurationOffMs: options.minDurationOffMs ?? 500,
      medianWindow: options.medianWindow ?? 11,
      chunkLen: options.chunkLen,
      rightContext: options.rightContext,
      fifoLen: options.fifoLen,
      latencyPreset: options.latencyPreset,
    }
  );

  if (!initResult.success) {
    throw sdkInitError(
      diarizationCode(initResult.errorCode, DiarizationErrorCode.INIT_FAILED),
      initResult.error ??
        'Failed to initialize streaming diarization native engine',
      initResult
    );
  }

  let released = false;

  const assertNotReleased = () => {
    if (released) {
      throw sdkError(
        DiarizationErrorCode.DESTROYED,
        `StreamingDiarizationEngine [${instanceId}] has already been destroyed`
      );
    }
  };

  const executionProvider = executionProviderOf(initResult);

  return {
    instanceId,
    executionProvider,
    providerAttempts: providerAttemptsOf(initResult),
    sampleRate: initResult.sampleRate ?? 16000,
    maxSpeakers: initResult.maxSpeakers ?? 4,
    feedSamples: initResult.feedSamples ?? 160000,
    strideSamples: initResult.strideSamples ?? 158720,
    latencyUs: Math.round((initResult.latencySeconds ?? 10.0) * 1_000_000),

    async startPipeline(
      audioIn: LiveAudioBufferIdSource,
      segmentOut: LiveSegmentBufferIdSource,
      pipelineOptions?: StreamingDiarizationOptions
    ): Promise<DiarizationPipelineHandle> {
      assertNotReleased();
      const audioInId = resolvePipelineAudioBufferId(audioIn);
      const segmentOutId = resolvePipelineSegmentBufferId(segmentOut);

      if (!audioInId.startsWith('live_')) {
        throw sdkError(
          DiarizationErrorCode.INVALID_ARGUMENT,
          `Expected live audio buffer (live_*) for audioIn, got: ${audioInId}`
        );
      }
      if (!segmentOutId.startsWith('seg_live_')) {
        throw sdkError(
          DiarizationErrorCode.INVALID_ARGUMENT,
          `Expected live segment buffer (seg_live_*) for segmentOut, got: ${segmentOutId}`
        );
      }

      const res = await SherpaOnnx.startStreamingDiarizationPipeline(
        instanceId,
        audioInId,
        segmentOutId,
        pipelineOptions as unknown as Record<string, unknown>
      );

      return createDiarizationPipelineHandle(instanceId, res.pipelineId);
    },

    async feed(
      audioIn: OfflineAudioBufferIdSource,
      feedOptions?: StreamingDiarizationFeedOptions
    ): Promise<Array<{ startUs: number; endUs: number; speaker: number }>> {
      assertNotReleased();
      throwIfOrchestrationAborted(feedOptions?.signal);
      const audioInId = resolvePipelineAudioBufferId(audioIn);
      const res = await SherpaOnnx.feedStreamingDiarization(
        instanceId,
        audioInId
      );
      if (!res.success) {
        throw sdkRunError(
          diarizationCode(res.errorCode, DiarizationErrorCode.FAILED),
          res.error ?? 'Feed streaming diarization failed',
          executionProvider
        );
      }
      return diarizationSpansToUs(res.segments ?? []);
    },

    async flush(
      flushOptions?: StreamingDiarizationFeedOptions
    ): Promise<Array<{ startUs: number; endUs: number; speaker: number }>> {
      assertNotReleased();
      throwIfOrchestrationAborted(flushOptions?.signal);
      const res = await SherpaOnnx.flushStreamingDiarization(instanceId);
      if (!res.success) {
        throw sdkRunError(
          diarizationCode(res.errorCode, DiarizationErrorCode.FAILED),
          res.error ?? 'Flush streaming diarization failed',
          executionProvider
        );
      }
      return diarizationSpansToUs(res.segments ?? []);
    },

    async reset(): Promise<void> {
      assertNotReleased();
      await SherpaOnnx.resetStreamingDiarization(instanceId);
    },

    async destroy(): Promise<void> {
      if (released) return;
      released = true;
      await SherpaOnnx.destroyStreamingDiarization(instanceId);
    },
  };
}
