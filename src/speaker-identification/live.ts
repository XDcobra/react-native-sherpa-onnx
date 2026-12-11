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
import {
  finalizeLiveSegmentBuffer,
  readLiveSegment,
  resolveLiveSegmentBufferId,
  subscribeLiveSegmentBufferEvents,
} from '../segmentbuffer';
import type {
  LiveSegmentBufferIdSource,
  LiveSegmentBufferRef,
  LiveSegmentBufferSegmentAppendedEvent,
  SegmentMeta,
  SpeakerIdentificationSpeechSegmentPayload,
  SpeechSegmentMeta,
} from '../segmentbuffer/types';
import type {
  SpeakerEmbeddingEngine,
  SpeakerEmbeddingManager,
} from '../speaker-embedding/types';
import type { SpeakerIdentificationPipelineHandle } from './streamingTypes';
import type {
  SpeakerIdentificationLiveLabeledSegmentEvent,
  SpeakerIdentificationLiveLabelOptions,
} from './types';
import { sdkError } from '../sdkError';

const DEFAULT_THRESHOLD = 0.5;

function resolveThreshold(
  options?: SpeakerIdentificationLiveLabelOptions
): number {
  const t = options?.threshold;
  return typeof t === 'number' && Number.isFinite(t) ? t : DEFAULT_THRESHOLD;
}

function assertLiveLabelOptions(
  options: SpeakerIdentificationLiveLabelOptions
): void {
  if (options?.onLabeled != null && typeof options.onLabeled !== 'function') {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_INVALID_OPTIONS',
      'options.onLabeled must be a function'
    );
  }
}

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

function mapAppendedEventToLabeled(
  event: LiveSegmentBufferSegmentAppendedEvent,
  meta: SegmentMeta | undefined
): SpeakerIdentificationLiveLabeledSegmentEvent | null {
  if (event.kind !== 'speech') return null;
  if (!meta || meta.kind !== 'speech') return null;
  const payload = (meta as SpeechSegmentMeta).payload as
    | SpeakerIdentificationSpeechSegmentPayload
    | undefined;
  if (payload?.source !== 'sid') return null;

  const labeled: SpeakerIdentificationLiveLabeledSegmentEvent = {
    segmentIndex: event.segmentIndex,
    startSample: event.startSample,
    endSample: event.endSample,
    sampleRate: event.sampleRate,
    durationUs: event.durationUs,
    speakerName: payload.speakerName,
  };
  if (
    typeof event.confidence === 'number' &&
    Number.isFinite(event.confidence)
  ) {
    labeled.confidence = event.confidence;
  }
  return labeled;
}

/**
 * The pipeline that owns a segments-out buffer: the newest start that claimed it. A start that
 * replaces a running pipeline on the same buffer stops the old one, whose completion must not
 * finalize the buffer the new pipeline now writes to.
 */
const segmentsOutOwners = new Map<string, symbol>();

function createSpeakerIdentificationPipelineHandle(
  instanceId: string,
  pipelineId: string,
  attachedEngineId: string,
  segmentsOutId: string,
  ownerToken: symbol,
  onLabeled?: (event: SpeakerIdentificationLiveLabeledSegmentEvent) => void
): SpeakerIdentificationPipelineHandle {
  let unsubEvents: (() => void) | null = null;
  if (onLabeled) {
    unsubEvents = subscribeLiveSegmentBufferEvents(segmentsOutId, {
      onSegmentAppended: (event) => {
        readLiveSegment(event)
          .then((meta) => {
            const labeled = mapAppendedEventToLabeled(event, meta);
            if (labeled) onLabeled(labeled);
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
    // A pipeline that a newer start on the same segments-out buffer replaced leaves the buffer
    // open: the newer pipeline writes to it.
    if (segmentsOutOwners.get(segmentsOutId) === ownerToken) {
      segmentsOutOwners.delete(segmentsOutId);
      await finalizeLiveSegmentBuffer(segmentsOutId).catch(() => undefined);
    }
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
 * Live overload for SID: attach speech segmentation to `audioIn`, label each
 * committed utterance into `segmentsOut` via a native OfflineLivePipelineWorker.
 *
 * Maintainer note: native drain — see docs/internal/live-overload.md §11.
 */
export async function labelLiveSegments(
  embeddingEngine: SpeakerEmbeddingEngine,
  manager: SpeakerEmbeddingManager,
  audioIn: LiveAudioBufferIdSource,
  segmentsOut: LiveSegmentBufferIdSource,
  options: SpeakerIdentificationLiveLabelOptions
): Promise<SpeakerIdentificationPipelineHandle> {
  assertLiveLabelOptions(options);

  if (!isLiveAudioSource(audioIn) || !isLiveSegmentSource(segmentsOut)) {
    throw sdkError(
      'SPEAKER_IDENTIFICATION_INVALID_ARGUMENT',
      'labelLiveSegments() requires (LiveAudio, LiveSegment, options). ' +
        'For offline labeling use labelOfflineSegments(OfflineAudio, OfflineSegment, OfflineSegment, options?).'
    );
  }

  const { policy } = validateLiveOfflinePipelineOptions({
    featureName: 'live offline speaker identification',
    domain: 'speech',
    supportedEvaluators: ['speech_energy_silence', 'speech_vad_model'],
    segmentation: options.segmentation,
  });

  const audioInId = resolvePipelineAudioBufferId(
    audioIn as PipelineAudioBufferIdSource
  );
  const segmentsOutId = resolveLiveSegmentBufferId(segmentsOut);
  const threshold = resolveThreshold(options);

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
      'SPEAKER_IDENTIFICATION_LABEL_FAILED',
      'segmentation engine did not produce a segment buffer for speech domain'
    );
  }

  // Claim the segments-out buffer before the native start (it stops a pipeline it replaces, whose
  // completion can arrive before the start resolves).
  const ownerToken = Symbol(segmentsOutId);
  const previousOwner = segmentsOutOwners.get(segmentsOutId);
  segmentsOutOwners.set(segmentsOutId, ownerToken);
  let pipelineId: string;
  try {
    const result =
      await SherpaOnnx.startSpeakerIdentificationOfflineLivePipeline(
        embeddingEngine.instanceId,
        manager.managerId,
        audioInId,
        segmentsOutId,
        {
          attachedSegmentationEngineId: attached.engineId,
          segmentLiveBufferId,
          threshold,
        }
      );
    pipelineId = result.pipelineId;
  } catch (err) {
    if (segmentsOutOwners.get(segmentsOutId) === ownerToken) {
      if (previousOwner) segmentsOutOwners.set(segmentsOutId, previousOwner);
      else segmentsOutOwners.delete(segmentsOutId);
    }
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw err;
  }

  return createSpeakerIdentificationPipelineHandle(
    embeddingEngine.instanceId,
    pipelineId,
    attached.engineId,
    segmentsOutId,
    ownerToken,
    options.onLabeled
  );
}
