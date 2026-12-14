import SherpaOnnx from '../NativeSherpaOnnx';
import { resolveOfflineRunAudioBufferId } from '../audiobuffer';
import { runOfflineAudioMultiOutputPipeline } from '../pipeline/offlineOrchestrator';
import type { AudioToAudioOrchestrationResult } from '../pipeline/offlineOrchestrator';
import type {
  OfflineAudioBufferIdSource,
  OfflineAudioBufferRef,
} from '../audiobuffer/types';
import type { SegmentationPolicy } from '../segment/engine-types';
import { validateSegmentationConfig } from '../segment/validation';
import type { SeparateOptions, SeparationResult } from './types';
import { SeparationErrorCode } from './customConfig';
import { sdkError } from '../sdkError';

const DEFAULT_SEPARATION_SEGMENTATION_POLICY: SegmentationPolicy = {
  evaluator: 'speech_energy_silence',
  silenceThresholdMs: 500,
  energyThresholdDb: -40,
  minSegmentMs: 1000,
  maxSegmentMs: 120000,
  hangoverMs: 300,
};

/**
 * Single batch call — used by MVP direct path and as orchestrator primitive. With an
 * `operationId`, native reports chunk progress as `separationProgress` events.
 */
export async function runOfflineSeparationDirect(
  instanceId: string,
  audioIn: OfflineAudioBufferIdSource,
  audioOuts: readonly OfflineAudioBufferIdSource[],
  operationId?: string
): Promise<void> {
  const inId = resolveOfflineRunAudioBufferId(audioIn);
  const outIds = audioOuts.map((out) => resolveOfflineRunAudioBufferId(out));
  // With an operationId native emits `separationProgress` events for it.
  await SherpaOnnx.separateOfflineAudioBuffers(
    instanceId,
    inId,
    outIds,
    operationId ?? null
  );
}

export type SeparationPipelineOrchestrationResult = SeparationResult & {
  outputBuffers?: readonly OfflineAudioBufferRef[];
};

export async function runOfflineSeparationPipeline(
  audioIn: OfflineAudioBufferIdSource,
  instanceId: string,
  audioOuts: readonly OfflineAudioBufferIdSource[],
  options: SeparateOptions = {}
): Promise<SeparationPipelineOrchestrationResult> {
  const numStems = await SherpaOnnx.getSeparationNumStems(instanceId);
  if (audioOuts.length !== numStems) {
    throw sdkError(
      SeparationErrorCode.INVALID_ARGUMENT,
      `separate() expects ${numStems} output buffers, got ${audioOuts.length}`
    );
  }

  const segmentation = validateSegmentationConfig({
    mode: options.segmentation?.mode,
    policy: options.segmentation?.policy,
    featureName: 'offline source separation',
    domain: 'speech',
    supportsManual: false,
    defaultPolicy: DEFAULT_SEPARATION_SEGMENTATION_POLICY,
  });

  const orchestrated: AudioToAudioOrchestrationResult<
    readonly OfflineAudioBufferRef[]
  > = await runOfflineAudioMultiOutputPipeline(
    audioIn,
    numStems,
    async (segIn, segOuts) => {
      await SherpaOnnx.separateOfflineAudioBuffers(
        instanceId,
        segIn.bufferId,
        segOuts.map((out) => out.bufferId),
        null
      );
    },
    {
      segmentation,
      errorRecovery: options.errorRecovery,
      maxRetriesPerSegment: options.maxRetriesPerSegment,
      retryExhaustedFallback: options.retryExhaustedFallback,
      onProgress: options.onProgress,
      overlapSamples: options.overlapSamples,
      preserveTiming: options.preserveTiming,
      signal: options.signal,
    }
  );

  return {
    status: orchestrated.status,
    totalSegments: orchestrated.totalSegments,
    completedSegments: orchestrated.completedSegments,
    skippedSegments: orchestrated.skippedSegments,
    ...(orchestrated.failedSegment
      ? { failedSegment: orchestrated.failedSegment }
      : {}),
    processingTimeMs: orchestrated.processingTimeMs,
    timeline: orchestrated.timeline,
    ...(orchestrated.outputBuffer != null
      ? { outputBuffers: orchestrated.outputBuffer }
      : {}),
  };
}
