/**
 * Speaker Diarization feature module.
 *
 * Offline batch diarization via `createDiarization` + `engine.diarize(audioIn, segmentOut)`.
 * Detect for pyannote / reverb segmentation packs is also exported.
 */

import {
  createInstanceIdFactory,
  createEngineLifecycle,
} from '../engine/engineLifecycle';
import { NativeEventEmitter, NativeModules } from 'react-native';
import SherpaOnnx from '../NativeSherpaOnnx';
import {
  getPipelineAudioBufferInfo,
  resolvePipelineAudioBufferId,
} from '../audiobuffer';
import {
  getPipelineSegmentBufferInfo,
  resolveOfflineSegmentBufferId,
} from '../segmentbuffer';
import type { OfflineSegmentBufferInfo } from '../segmentbuffer/types';
import type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';
import type {
  DiarizationClusterEmbedding,
  DiarizationEngine,
  DiarizationProgress,
  DiarizationProgressPhase,
  DiarizationInitializeOptions,
  DiarizationReclusterOptions,
  DiarizeOptions,
  DiarizeResult,
} from './types';
import { DiarizationErrorCode } from './types';
import { buildDiarizationInitBridgeOptions } from './diarizationNativeBridge';
import { sdkError } from '../sdkError';
import { diarizationSpansToUs } from './spans';
import {
  executionProviderOf,
  providerAttemptsOf,
  sdkInitError,
} from '../provider';

export type {
  DetectedModelEntry,
  DetectionSource,
  DiarizationClusterEmbedding,
  DiarizationConcreteModelType,
  DiarizationDetectModelResult,
  DiarizationModelType,
  DiarizationEmbeddingOptions,
  DiarizationEngine,
  DiarizationInitializeOptions,
  DiarizationProgress,
  DiarizationProgressPhase,
  DiarizationNameSearch,
  DiarizationReclusterOptions,
  DiarizationSegmentationOptions,
  DiarizeOptions,
  DiarizeResult,
  MapDiarizationToNamesOptions,
  MapDiarizationToNamesResult,
  NamedDiarizationSpan,
} from './types';

export {
  DETECTION_SOURCES,
  DIARIZATION_MODEL_TYPES,
  DiarizationErrorCode,
  isDetectionSource,
} from './types';

export type {
  DiarizationCustomConfig,
  DiarizationCustomPathKey,
} from './customConfig';

export {
  assertDiarizationCustomConfig,
  resolveDiarizationCustomConfigPaths,
} from './customConfig';

export { mapDiarizationToNames } from './mapDiarizationToNames';

const nextDiarizationInstanceId = createInstanceIdFactory('diarization');
let diarizationProgressOpCounter = 0;

const DIARIZATION_PROGRESS_PHASES: readonly DiarizationProgressPhase[] = [
  'segmentation',
  'embedding',
  'clustering',
];

/**
 * Forwards native `diarizationProgress` events of one run (matched by
 * `operationId`) to `onProgress`, with a fraction that never goes back.
 */
function subscribeDiarizationProgress(
  operationId: string,
  startedAtMs: number,
  onProgress: (progress: DiarizationProgress) => void
): { remove(): void; lastFraction(): number } {
  let last = 0;
  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  const subscription = emitter.addListener(
    'diarizationProgress',
    (event: {
      operationId?: string;
      fraction?: number;
      phase?: string;
      current?: number;
      total?: number;
    }) => {
      if (event?.operationId !== operationId) return;
      if (
        typeof event.fraction !== 'number' ||
        !Number.isFinite(event.fraction)
      )
        return;
      const fraction = Math.max(last, Math.min(1, Math.max(0, event.fraction)));
      last = fraction;
      const phase = DIARIZATION_PROGRESS_PHASES.find((p) => p === event.phase);
      const total =
        typeof event.total === 'number' && event.total > 0
          ? Math.trunc(event.total)
          : 1;
      const current =
        typeof event.current === 'number' && event.current >= 0
          ? Math.min(total, Math.trunc(event.current))
          : 0;
      try {
        onProgress({
          currentSegment: current,
          totalSegments: total,
          fraction,
          currentSegmentDurationUs: 0,
          elapsedMs: Date.now() - startedAtMs,
          ...(phase ? { phase } : {}),
        });
      } catch {
        // Errors thrown by the callback are ignored.
      }
    }
  );
  return {
    remove: () => subscription.remove(),
    lastFraction: () => last,
  };
}

function asOfflineSegmentBufferInfo(
  info: { kind?: string; segmentCount?: number; bufferId?: string },
  label: string
): OfflineSegmentBufferInfo {
  if (info.kind !== 'offlineSegmentBuffer') {
    throw sdkError(
      DiarizationErrorCode.INVALID_ARGUMENT,
      `${label} must be an offline segment buffer`
    );
  }
  return info as OfflineSegmentBufferInfo;
}

function validateInitOptions(options: DiarizationInitializeOptions): void {
  if (options == null || typeof options !== 'object') {
    throw sdkError(
      DiarizationErrorCode.INVALID_ARGUMENT,
      `options must be an object`
    );
  }
  if (options.segmentation?.modelSource == null) {
    throw sdkError(
      DiarizationErrorCode.INVALID_ARGUMENT,
      `segmentation.modelSource is required`
    );
  }
  if (options.embedding?.modelSource == null) {
    throw sdkError(
      DiarizationErrorCode.INVALID_ARGUMENT,
      `embedding.modelSource is required`
    );
  }
  if (
    options.segmentation.windowShiftRatio != null &&
    (typeof options.segmentation.windowShiftRatio !== 'number' ||
      !(options.segmentation.windowShiftRatio >= 0) ||
      options.segmentation.windowShiftRatio > 1)
  ) {
    throw sdkError(
      DiarizationErrorCode.INVALID_ARGUMENT,
      `windowShiftRatio must be in [0, 1]`
    );
  }
  const minActiveRatio = options.clustering?.minActiveRatio;
  if (
    minActiveRatio != null &&
    (typeof minActiveRatio !== 'number' ||
      !(minActiveRatio >= 0) ||
      minActiveRatio > 1)
  ) {
    throw sdkError(
      DiarizationErrorCode.INVALID_ARGUMENT,
      `clustering.minActiveRatio must be in [0, 1]`
    );
  }
}

export { detectDiarizationModel } from './detectDiarizationModel';

/** A cancel through `signal`: `name: 'AbortError'`, like the other offline engines. */
function diarizationAbortError(): Error {
  return sdkError(DiarizationErrorCode.CANCELLED, `operation cancelled`, {
    assign: { name: 'AbortError' },
  });
}

async function finishDiarizeResult(params: {
  nativeResult: {
    success: boolean;
    error?: string;
    errorCode?: string;
    segments?: Array<{ start: number; end: number; speaker: number }>;
    segmentCount?: number;
    numSpeakers: number;
    sampleRate: number;
    speakersPerFrame?: number[];
  };
  startedAtMs: number;
  engineSampleRate: number;
  diarizeOptions?: DiarizeOptions;
}): Promise<DiarizeResult> {
  const { nativeResult, startedAtMs, engineSampleRate, diarizeOptions } =
    params;

  if (!nativeResult.success) {
    const code =
      typeof nativeResult.errorCode === 'string' &&
      nativeResult.errorCode.length > 0
        ? nativeResult.errorCode
        : DiarizationErrorCode.INVALID_ARGUMENT;
    if (
      code === DiarizationErrorCode.CANCELLED ||
      code === 'DIARIZATION_CANCELLED'
    ) {
      // Stopped through the caller's signal: reject like the other engines.
      if (diarizeOptions?.signal?.aborted) throw diarizationAbortError();
      return {
        status: 'cancelled',
        numSpeakers: 0,
        segmentCount: 0,
        sampleRate: nativeResult.sampleRate || engineSampleRate,
        processingTimeMs: Date.now() - startedAtMs,
      };
    }
    throw sdkError(code, nativeResult.error?.trim() || 'diarization failed');
  }

  const sr =
    nativeResult.sampleRate > 0 ? nativeResult.sampleRate : engineSampleRate;
  const count =
    typeof nativeResult.segmentCount === 'number' &&
    Number.isFinite(nativeResult.segmentCount)
      ? Math.max(0, nativeResult.segmentCount)
      : nativeResult.segments?.length ?? 0;

  if (diarizeOptions?.onProgress) {
    const progress: OrchestrationProgress = {
      currentSegment: Math.max(1, count),
      totalSegments: Math.max(1, count),
      fraction: 1,
      currentSegmentDurationUs: 0,
      elapsedMs: Date.now() - startedAtMs,
    };
    diarizeOptions.onProgress(progress);
  }

  const numSpeakers =
    Array.isArray(nativeResult.segments) && nativeResult.segments.length > 0
      ? new Set(nativeResult.segments.map((s) => s.speaker)).size
      : nativeResult.numSpeakers ?? 0;

  return {
    status: 'complete',
    numSpeakers,
    segmentCount: count,
    sampleRate: sr,
    processingTimeMs: Date.now() - startedAtMs,
    ...(Array.isArray(nativeResult.segments)
      ? { segments: diarizationSpansToUs(nativeResult.segments) }
      : {}),
    ...(diarizeOptions?.includeOverlap &&
    Array.isArray(nativeResult.speakersPerFrame)
      ? { speakersPerFrame: nativeResult.speakersPerFrame }
      : {}),
  };
}

/**
 * Create an offline speaker-diarization engine. Call `destroy()` when finished.
 * @throws {Error} `DIARIZATION_INVALID_ARGUMENT` — options, model sources, or custom paths are invalid.
 * @throws {Error} Native init failed (`Diarization initialization failed` / `DIARIZATION_INIT_FAILED`).
 */
export async function createDiarization(
  options: DiarizationInitializeOptions
): Promise<DiarizationEngine> {
  validateInitOptions(options);

  const instanceId = nextDiarizationInstanceId();
  const bridgeOptions = await buildDiarizationInitBridgeOptions(options);
  const init = await SherpaOnnx.initializeDiarization(
    instanceId,
    bridgeOptions
  );

  if (!init.success) {
    const nativeError = typeof init.error === 'string' ? init.error.trim() : '';
    throw sdkInitError(
      'DIARIZATION_INIT_FAILED',
      nativeError.length > 0
        ? `Diarization initialization failed: ${nativeError}`
        : `Diarization initialization failed for ${instanceId}`,
      init
    );
  }

  const sampleRate =
    typeof init.sampleRate === 'number' && init.sampleRate > 0
      ? init.sampleRate
      : 0;

  /** Effective clustering confidence flag (init default false; recluster may override). */
  let computeConfidence = options.clustering?.computeConfidence === true;
  const lifecycle = createEngineLifecycle({
    destroyedCode: DiarizationErrorCode.DESTROYED,
    instanceId,
    label: 'Diarization instance',
  });
  const guard = lifecycle.guard;

  return {
    instanceId,
    executionProvider: executionProviderOf(init),
    providerAttempts: providerAttemptsOf(init),
    sampleRate,

    async diarize(audioIn, segmentOut, diarizeOptions) {
      guard();
      if (
        diarizeOptions?.onProgress != null &&
        typeof diarizeOptions.onProgress !== 'function'
      ) {
        throw sdkError(
          DiarizationErrorCode.INVALID_ARGUMENT,
          `options.onProgress must be a function`
        );
      }

      const startedAtMs = Date.now();
      const audioInBufferId = resolvePipelineAudioBufferId(audioIn);
      const segmentOutBufferId = resolveOfflineSegmentBufferId(segmentOut);

      const audioInfo = await getPipelineAudioBufferInfo(audioInBufferId);
      if (audioInfo.kind !== 'offlinePcmBuffer') {
        throw sdkError(
          DiarizationErrorCode.INVALID_ARGUMENT,
          `audioIn must be an offline audio buffer`
        );
      }
      const segmentOutInfo = asOfflineSegmentBufferInfo(
        await getPipelineSegmentBufferInfo(segmentOutBufferId),
        'segmentOut'
      );
      if ((segmentOutInfo.segmentCount ?? 0) > 0) {
        throw sdkError(
          DiarizationErrorCode.INVALID_ARGUMENT,
          `segmentOut must be an empty offline segment buffer`
        );
      }

      let abortHandler: (() => void) | null = null;
      const operationId = diarizeOptions?.onProgress
        ? `diar_${Date.now()}_${++diarizationProgressOpCounter}`
        : undefined;
      let progressSubscription: { remove(): void } | null = null;
      try {
        if (diarizeOptions?.signal) {
          if (diarizeOptions.signal.aborted) throw diarizationAbortError();
          abortHandler = () => {
            Promise.resolve(SherpaOnnx.cancelDiarization(instanceId)).catch(
              () => undefined
            );
          };
          diarizeOptions.signal.addEventListener('abort', abortHandler);
        }

        if (operationId && diarizeOptions?.onProgress) {
          progressSubscription = subscribeDiarizationProgress(
            operationId,
            startedAtMs,
            diarizeOptions.onProgress
          );
        }

        const includeOverlap = diarizeOptions?.includeOverlap === true;
        const nativeResult = await SherpaOnnx.diarizeOffline(
          instanceId,
          audioInBufferId,
          segmentOutBufferId,
          includeOverlap,
          operationId || null
        );
        // Native events are posted asynchronously; drop late ones so the
        // final event below stays the last one.
        progressSubscription?.remove();
        progressSubscription = null;
        return finishDiarizeResult({
          nativeResult,
          startedAtMs,
          engineSampleRate: sampleRate,
          diarizeOptions,
        });
      } finally {
        progressSubscription?.remove();
        if (abortHandler && diarizeOptions?.signal) {
          diarizeOptions.signal.removeEventListener('abort', abortHandler);
        }
      }
    },

    async recluster(reclusterOptions?: DiarizationReclusterOptions) {
      guard();
      const startedAtMs = Date.now();
      const numClusters =
        typeof reclusterOptions?.numClusters === 'number'
          ? reclusterOptions.numClusters
          : -1;
      const threshold =
        typeof reclusterOptions?.threshold === 'number'
          ? reclusterOptions.threshold
          : 0.5;
      if (typeof reclusterOptions?.computeConfidence === 'boolean') {
        computeConfidence = reclusterOptions.computeConfidence;
      }
      const nativeResult = await SherpaOnnx.reclusterDiarization(
        instanceId,
        numClusters,
        threshold,
        computeConfidence
      );
      if (!nativeResult.success) {
        const code =
          nativeResult.errorCode ?? DiarizationErrorCode.INVALID_ARGUMENT;
        throw sdkError(code, nativeResult.error?.trim() || 'recluster failed');
      }
      // Recluster updates native cache only — caller re-reads via a fresh
      // diarize() into a new empty segment buffer, or uses getClusterEmbeddings.
      return {
        status: 'complete' as const,
        numSpeakers: nativeResult.numSpeakers ?? 0,
        segmentCount: nativeResult.segments?.length ?? 0,
        sampleRate: nativeResult.sampleRate || sampleRate,
        processingTimeMs: Date.now() - startedAtMs,
        ...(Array.isArray(nativeResult.segments)
          ? { segments: diarizationSpansToUs(nativeResult.segments) }
          : {}),
      };
    },

    async getClusterEmbeddings(): Promise<DiarizationClusterEmbedding[]> {
      guard();
      const rows = await SherpaOnnx.getDiarizationClusterEmbeddings(instanceId);
      return (rows ?? []).map((row) => ({
        speaker: row.speaker,
        embedding: Float32Array.from(row.embedding ?? []),
      }));
    },

    destroy(): Promise<void> {
      return lifecycle.destroyOnce(async () => {
        await SherpaOnnx.destroyDiarization(instanceId);
      });
    },
  };
}

export { createStreamingDiarization } from './streaming';
export { STREAMING_DIARIZATION_MODEL_TYPES } from './streamingTypes';
export type {
  StreamingDiarizationConcreteModelType,
  StreamingDiarizationModelType,
  StreamingDiarizationInitializeOptionsShared,
  StreamingDiarizationAutoInitializeOptions,
  StreamingDiarizationCustomInitializeOptions,
  StreamingDiarizationInitializeOptions,
  StreamingDiarizationOptions,
  StreamingDiarizationFeedOptions,
  DiarizationPipelineHandle,
  StreamingDiarizationEngine,
} from './streamingTypes';
