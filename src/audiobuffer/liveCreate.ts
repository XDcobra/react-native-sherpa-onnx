/**
 * Creation of live audio buffers, shared by the public `createEmptyLiveAudioBuffer` and the
 * SDK's own accumulators. Internal: not exported from the public audiobuffer entry, so the
 * SDK-owned spool variant stays out of the published API.
 */

import { TurboModuleRegistry } from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import {
  normalizeSegmentationMode,
  registerAttachedSegmentationEngine,
  registerLiveAudioSegmentation,
  setAssociatedAudioSegmentBuffer,
} from '../segment/runtime-state';
import { sdkError } from '../sdkError';
import { subscribeLiveAudioBufferEvents } from './index';
import type {
  CreateEmptyLiveAudioBufferOptions,
  LiveAudioBufferInfo,
  LiveAudioBufferRef,
  LiveBufferHandleRecording,
} from './types';

const getNative = (): Spec =>
  TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

export const DEFAULT_PIPELINE_SAMPLE_RATE_HZ = 16000;

const DEFAULT_SPEECH_SEGMENTATION_POLICY = {
  evaluator: 'speech_energy_silence' as const,
  silenceThresholdMs: 500,
  energyThresholdDb: -40,
  minSegmentMs: 1000,
  maxSegmentMs: 30000,
  hangoverMs: 300,
};

/** A retention cap is a finite number of milliseconds > 0. */
function assertRetentionCap(maxMs: unknown, label: string): void {
  if (typeof maxMs !== 'number' || !Number.isFinite(maxMs) || maxMs <= 0) {
    throw sdkError(
      'AUDIO_INVALID_ARGUMENT',
      `${label} must be a finite number > 0`
    );
  }
}

/** A spool path is a non-empty string; `optional` lets `maxDuration` leave it out. */
function assertRetentionPath(
  path: unknown,
  label: string,
  optional: boolean
): void {
  if (path === undefined && optional) return;
  if (typeof path !== 'string' || path.trim().length === 0) {
    throw sdkError(
      'AUDIO_INVALID_ARGUMENT',
      `${label} must be a non-empty file path`
    );
  }
}

/**
 * Same as `createEmptyLiveAudioBuffer`, but a `{ mode: 'path' }` spool is a file the
 * SDK owns: release deletes it, and a move into an offline buffer adopts and later deletes
 * it. For the SDK's own accumulators (orchestration, ranges).
 */
export async function createSdkSpoolLiveAudioBuffer(
  options: CreateEmptyLiveAudioBufferOptions
): Promise<LiveAudioBufferRef> {
  return createLiveAudioBuffer(options, true);
}

export async function createLiveAudioBuffer(
  options: CreateEmptyLiveAudioBufferOptions,
  temporarySpool: boolean
): Promise<LiveAudioBufferRef> {
  const {
    onFramesAppended,
    onSegment,
    onError,
    onMicInputChanged,
    onMicPaused,
    onMicResumed,
    onMicInterruptionEnded,
    streamEvents,
    retention,
  } = options;

  const fr = streamEvents?.framesAppended;
  const nativeEmitAppendedEvents =
    fr !== undefined ? fr.enabled === true : Boolean(onFramesAppended);
  const appendEventMinIntervalMs =
    fr !== undefined
      ? typeof fr.minIntervalMs === 'number' &&
        Number.isFinite(fr.minIntervalMs)
        ? Math.max(0, Math.trunc(fr.minIntervalMs))
        : 0
      : 0;

  // Parse retention union into flat native args
  let retentionMode: string | undefined;
  let retentionMs: number | undefined;
  let retentionPath: string | undefined;
  let retentionTrim: string | undefined;
  let retentionTrimMaxMs: number | undefined;

  if (retention === undefined || retention === 'auto') {
    retentionMode = 'auto';
  } else if (retention === 'session') {
    retentionMode = 'session';
  } else if (retention === 'none') {
    retentionMode = 'none';
  } else if (
    typeof retention === 'object' &&
    retention.mode === 'maxDuration'
  ) {
    assertRetentionCap(retention.maxMs, 'retention.maxMs');
    assertRetentionPath(retention.path, 'retention.path', true);
    retentionMode = 'maxDuration';
    retentionMs = retention.maxMs;
    retentionPath = retention.path;
  } else if (typeof retention === 'object' && retention.mode === 'path') {
    assertRetentionPath(retention.path, 'retention.path', false);
    retentionMode = 'path';
    retentionPath = retention.path;
    if (retention.trim === 'auto' || retention.trim === 'session') {
      retentionTrim = retention.trim;
    } else if (
      typeof retention.trim === 'object' &&
      'maxMs' in retention.trim
    ) {
      assertRetentionCap(retention.trim.maxMs, 'retention.trim.maxMs');
      retentionTrim = 'maxDuration';
      retentionTrimMaxMs = retention.trim.maxMs;
    }
  }

  const result = await getNative().createEmptyLiveAudioBuffer({
    sampleRate: options.sampleRate ?? DEFAULT_PIPELINE_SAMPLE_RATE_HZ,
    channelCount: options.channelCount,
    ringMs: options.ringMs,
    retentionMode,
    retentionMs,
    retentionPath,
    retentionTrim,
    retentionTrimMaxMs,
    ...(temporarySpool && retentionMode === 'path'
      ? { retentionTemporary: true }
      : {}),
    emitAppendedEvents: nativeEmitAppendedEvents,
    appendEventMinIntervalMs,
  });

  const info = result as unknown as LiveAudioBufferInfo;

  const segmentationMode = normalizeSegmentationMode(
    options.segmentation?.mode,
    'off'
  );
  registerLiveAudioSegmentation(info.bufferId, segmentationMode);

  if (segmentationMode === 'auto') {
    try {
      const attached = await getNative().attachSegmentationEngine(
        info.bufferId,
        'speech',
        options.segmentation?.policy ?? DEFAULT_SPEECH_SEGMENTATION_POLICY
      );
      registerAttachedSegmentationEngine(
        info.bufferId,
        attached.engineId,
        'speech',
        {
          associatedSegmentBufferId:
            typeof attached.segmentBufferId === 'string'
              ? attached.segmentBufferId
              : undefined,
        }
      );
      if (typeof attached.segmentBufferId === 'string') {
        setAssociatedAudioSegmentBuffer(
          info.bufferId,
          attached.segmentBufferId
        );
      }
    } catch (error) {
      await getNative()
        .releasePipelineAudioBuffer(info.bufferId)
        .catch(() => {
          // Best-effort cleanup if native engine attachment fails.
        });
      throw error;
    }
  }

  const unsubscribeEvents =
    onFramesAppended ||
    onSegment ||
    onError ||
    onMicInputChanged ||
    onMicPaused ||
    onMicResumed ||
    onMicInterruptionEnded
      ? subscribeLiveAudioBufferEvents(info.bufferId, {
          onMicInputChanged,
          onMicPaused,
          onMicResumed,
          onMicInterruptionEnded,
          onFramesAppended,
          onSegment,
          onError,
        })
      : () => {};

  return {
    info,
    bufferId: info.bufferId as LiveBufferHandleRecording,
    unsubscribeEvents,
  };
}
