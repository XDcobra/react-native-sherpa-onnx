import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { createStreamingPipelineCompletionPromise } from '../audiobuffer/streamingPipelineCompletion';
import {
  markPipelineCompletionHandled,
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
} from '../audiobuffer/streamingPipelineControl';
import type {
  LiveAudioBufferIdSource,
  LiveAudioBufferRef,
  PipelineAudioBufferIdSource,
} from '../audiobuffer/types';
import type {
  StreamingPipelineCompletion,
  StreamingPipelineStatus,
} from '../audiobuffer/streamingPipelineTypes';
import { validateLiveOfflinePipelineOptions } from '../livePipeline';
import SherpaOnnx from '../NativeSherpaOnnx';
import {
  attachSegmentationEngine,
  detachSegmentationEngine,
  getSegmentationEngineInfo,
} from '../segment';
import { resolveLiveSegmentBufferId } from '../segmentbuffer';
import type {
  LiveSegmentBufferIdSource,
  LiveSegmentBufferRef,
} from '../segmentbuffer/types';
import {
  readLiveTextSegment,
  resolvePipelineTextBufferId,
  subscribeLiveTextBufferEvents,
} from '../textbuffer';
import type {
  LiveTextBufferIdSource,
  LiveTextBufferRef,
  LiveTextSegment,
  PipelineTextBufferIdSource,
} from '../textbuffer/types';
import type { SegmentationPolicy } from '../segment/engine-types';
import type { AudioTaggingPipelineHandle } from './streamingTypes';
import {
  AUDIO_TAGGING_LIVE_MIN_SPAN_MS,
  AudioTaggingErrorCode,
  DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
} from './types';
import type {
  AudioTaggingEvent,
  AudioTaggingLivePipelineOptions,
  AudioTaggingLiveSegmentEvent,
  AudioTaggingResult,
} from './types';
import { sdkError } from '../sdkError';

export function isLiveAudioSource(
  buffer: unknown
): buffer is LiveAudioBufferIdSource {
  if (typeof buffer === 'string') return buffer.startsWith('live_');
  if (
    typeof buffer === 'object' &&
    buffer !== null &&
    'info' in buffer &&
    typeof (buffer as LiveAudioBufferRef).info === 'object' &&
    (buffer as LiveAudioBufferRef).info?.kind === 'livePcmBuffer'
  ) {
    return true;
  }
  return false;
}

export function isLiveTextSource(
  buffer: unknown
): buffer is LiveTextBufferIdSource {
  if (typeof buffer === 'string') return buffer.startsWith('txt_live_');
  if (
    typeof buffer === 'object' &&
    buffer !== null &&
    'info' in buffer &&
    typeof (buffer as LiveTextBufferRef).info === 'object' &&
    (buffer as LiveTextBufferRef).info?.kind === 'liveTextBuffer'
  ) {
    return true;
  }
  return false;
}

export function isLiveSegmentSource(
  buffer: unknown
): buffer is LiveSegmentBufferIdSource {
  if (typeof buffer === 'string') return buffer.startsWith('seg_live_');
  if (
    typeof buffer === 'object' &&
    buffer !== null &&
    'info' in buffer &&
    typeof (buffer as LiveSegmentBufferRef).info === 'object' &&
    (buffer as LiveSegmentBufferRef).info?.kind === 'liveSegmentBuffer'
  ) {
    return true;
  }
  return false;
}

function assertLiveOptions(options: AudioTaggingLivePipelineOptions): void {
  if (options?.onSegment != null && typeof options.onSegment !== 'function') {
    throw sdkError(
      AudioTaggingErrorCode.INVALID_ARGUMENT,
      `options.onSegment must be a function`
    );
  }
}

/** Read nested `meta.events` arrays (JSON-tree LiveText contract). */
function parseEventsFromMeta(meta: unknown): AudioTaggingEvent[] {
  if (meta == null || typeof meta !== 'object') return [];
  const raw: unknown = (meta as Record<string, unknown>).events;
  if (!Array.isArray(raw)) return [];
  const out: AudioTaggingEvent[] = [];
  for (const item of raw) {
    if (item == null || typeof item !== 'object') continue;
    const rec = item as Record<string, unknown>;
    const name = typeof rec.name === 'string' ? rec.name : '';
    const index =
      typeof rec.index === 'number' && Number.isFinite(rec.index)
        ? rec.index
        : -1;
    const prob =
      typeof rec.prob === 'number' && Number.isFinite(rec.prob) ? rec.prob : 0;
    if (!name) continue;
    out.push({ name, index, prob });
  }
  return out;
}

/**
 * Reject policies that cannot produce spans the live worker will accept.
 * Worker floor is {@link AUDIO_TAGGING_LIVE_MIN_SPAN_MS} (not policy-driven).
 */
export function assertAudioTaggingLiveSpanPolicy(
  policy: SegmentationPolicy
): void {
  const floor = AUDIO_TAGGING_LIVE_MIN_SPAN_MS;

  if (policy.evaluator === 'continuous_frames') {
    const intervalMs = policy.checkpointIntervalMs;
    if (
      typeof intervalMs !== 'number' ||
      !Number.isFinite(intervalMs) ||
      intervalMs < floor
    ) {
      throw sdkError(
        AudioTaggingErrorCode.INVALID_ARGUMENT,
        `continuous_frames requires ` +
          `checkpointIntervalMs >= ${floor}ms for live audio tagging ` +
          `(received ${String(
            intervalMs
          )}; shorter windows are skipped by the worker).`
      );
    }
    return;
  }

  if (policy.evaluator !== 'speech_energy_silence') {
    return;
  }

  const defaults = DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY;
  const minMs =
    typeof policy.minSegmentMs === 'number' &&
    Number.isFinite(policy.minSegmentMs)
      ? policy.minSegmentMs
      : defaults.minSegmentMs ?? floor;
  const maxMs =
    typeof policy.maxSegmentMs === 'number' &&
    Number.isFinite(policy.maxSegmentMs)
      ? policy.maxSegmentMs
      : defaults.maxSegmentMs ?? floor;

  if (minMs < floor) {
    throw sdkError(
      AudioTaggingErrorCode.INVALID_ARGUMENT,
      `speech_energy_silence ` +
        `minSegmentMs=${minMs} is below the live audio tagging minimum span of ` +
        `${floor}ms (shorter windows are skipped by the worker).`
    );
  }
  if (maxMs < floor) {
    throw sdkError(
      AudioTaggingErrorCode.INVALID_ARGUMENT,
      `speech_energy_silence ` +
        `maxSegmentMs=${maxMs} is below the live audio tagging minimum span of ` +
        `${floor}ms (energy windows would be skipped with no tags).`
    );
  }
  if (maxMs < minMs) {
    throw sdkError(
      AudioTaggingErrorCode.INVALID_ARGUMENT,
      `speech_energy_silence ` +
        `maxSegmentMs=${maxMs} must be >= minSegmentMs=${minMs}.`
    );
  }
}

function mapTextSegmentToLiveEvent(
  textSeg: LiveTextSegment
): AudioTaggingLiveSegmentEvent | null {
  const primaryName =
    typeof textSeg.text === 'string' ? textSeg.text.trim() : '';
  if (!primaryName) return null;

  // The worker writes the span as two token times: [startUs, endUs].
  const timestamps = Array.isArray(textSeg.timestampsUs)
    ? textSeg.timestampsUs
    : [];
  const startUs =
    typeof timestamps[0] === 'number' && Number.isFinite(timestamps[0])
      ? timestamps[0]
      : 0;
  const endUs =
    typeof timestamps[1] === 'number' && Number.isFinite(timestamps[1])
      ? timestamps[1]
      : startUs;
  const meta =
    textSeg.meta && typeof textSeg.meta === 'object'
      ? (textSeg.meta as Record<string, unknown>)
      : {};
  const metaDuration =
    typeof meta.durationUs === 'number' ? meta.durationUs : undefined;
  const durationUs =
    typeof metaDuration === 'number' && Number.isFinite(metaDuration)
      ? metaDuration
      : Math.max(0, endUs - startUs);

  const events = parseEventsFromMeta(meta);
  const primary =
    events.find((e) => e.name === primaryName) ??
    events[0] ??
    ({ name: primaryName, index: -1, prob: 0 } as AudioTaggingEvent);

  const result: AudioTaggingResult = {
    events: events.length > 0 ? events : [primary],
    primary,
    audioDurationUs: durationUs,
    elapsedMs: 0,
    topK: events.length > 0 ? events.length : 1,
  };

  return {
    segmentIndex: textSeg.segmentIndex,
    startUs,
    endUs,
    durationUs,
    result,
  };
}

function createAudioTaggingPipelineHandle(
  instanceId: string,
  pipelineId: string,
  attachedEngineId: string,
  textOut: LiveTextBufferIdSource,
  onSegment?: (event: AudioTaggingLiveSegmentEvent) => void
): AudioTaggingPipelineHandle {
  let unsubEvents: (() => void) | null = null;

  if (onSegment) {
    unsubEvents = subscribeLiveTextBufferEvents(textOut, {
      onSegment: (event) => {
        readLiveTextSegment(event, {
          includeTimestamps: true,
          includeMeta: true,
        })
          .then((segment) => {
            if (!segment) return;
            const mapped = mapTextSegmentToLiveEvent(segment);
            if (!mapped) return;
            onSegment(mapped);
          })
          .catch(() => undefined);
      },
    });
  }

  let cleanedUp = false;
  const cleanup = async (flushFinal: boolean): Promise<void> => {
    if (cleanedUp) return;
    cleanedUp = true;
    unsubEvents?.();
    unsubEvents = null;
    await detachSegmentationEngine(attachedEngineId, { flushFinal }).catch(
      () => undefined
    );
  };

  const rawCompleted = createStreamingPipelineCompletionPromise(pipelineId);
  const completed: Promise<StreamingPipelineCompletion> = rawCompleted.then(
    async (completion) => {
      await cleanup(completion.reason !== 'error');
      return completion;
    },
    async (err) => {
      await cleanup(false);
      throw err;
    }
  );
  markPipelineCompletionHandled(completed);

  return {
    instanceId,
    pipelineId,
    completed,
    async stop(): Promise<void> {
      await runStreamingPipelineStop(pipelineId, () =>
        SherpaOnnx.stopStreamingPipeline(pipelineId)
      );
      await completed.catch(() => undefined);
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
 * Live overload for audio tagging: attach segmentation to `audioIn`, tag each
 * committed span into `textOut` via a native OfflineLivePipelineWorker.
 *
 * Maintainer note: shared base contracts — see docs/internal/live-overload.md.
 */
export async function tagLiveOverload(
  instanceId: string,
  audioIn: LiveAudioBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options: AudioTaggingLivePipelineOptions
): Promise<AudioTaggingPipelineHandle> {
  assertLiveOptions(options);

  if (!isLiveAudioSource(audioIn) || !isLiveTextSource(textOut)) {
    throw sdkError(
      AudioTaggingErrorCode.INVALID_ARGUMENT,
      `tag(liveAudio, liveText, options) requires live buffers. ` +
        'For offline tagging use tag(OfflineAudio, options?).'
    );
  }

  if (
    options.targetSegmentBuffer != null &&
    !isLiveSegmentSource(options.targetSegmentBuffer)
  ) {
    throw sdkError(
      AudioTaggingErrorCode.INVALID_ARGUMENT,
      `options.targetSegmentBuffer must be a live segment buffer (seg_live_*)`
    );
  }

  const { policy } = validateLiveOfflinePipelineOptions({
    featureName: 'audio tagging',
    domain: 'speech',
    supportedEvaluators: ['speech_energy_silence', 'continuous_frames'],
    segmentation: options.segmentation,
  });
  assertAudioTaggingLiveSpanPolicy(policy);

  const audioInId = resolvePipelineAudioBufferId(
    audioIn as PipelineAudioBufferIdSource
  );
  const textOutId = resolvePipelineTextBufferId(
    textOut as PipelineTextBufferIdSource
  );
  const targetSegmentLiveBufferId = options.targetSegmentBuffer
    ? resolveLiveSegmentBufferId(options.targetSegmentBuffer)
    : null;

  const attached = await attachSegmentationEngine(
    audioIn as PipelineAudioBufferIdSource,
    { policy }
  );

  let engineInfo: Awaited<ReturnType<typeof getSegmentationEngineInfo>>;
  try {
    engineInfo = await getSegmentationEngineInfo(attached.engineId);
  } catch (err) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw err;
  }

  const segmentLiveBufferId = engineInfo.segmentBufferId;
  if (!segmentLiveBufferId) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw sdkError(
      AudioTaggingErrorCode.TAG_FAILED,
      `segmentation engine did not produce a segment buffer for speech domain`
    );
  }

  const topK =
    options.topK !== undefined && Number.isFinite(options.topK)
      ? options.topK
      : null;

  let pipelineId: string;
  try {
    const result = await SherpaOnnx.startAudioTaggingOfflineLivePipeline(
      instanceId,
      audioInId,
      textOutId,
      {
        attachedSegmentationEngineId: attached.engineId,
        segmentLiveBufferId,
        ...(targetSegmentLiveBufferId != null
          ? { targetSegmentLiveBufferId }
          : {}),
        ...(topK != null ? { topK } : {}),
      }
    );
    pipelineId = result.pipelineId;
  } catch (err) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw err;
  }

  return createAudioTaggingPipelineHandle(
    instanceId,
    pipelineId,
    attached.engineId,
    textOut,
    options.onSegment
  );
}
