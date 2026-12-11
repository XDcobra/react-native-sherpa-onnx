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
import { LanguageIdErrorCode } from './types';
import type {
  LanguageChangedEvent,
  LanguageIdSegmentEvent,
  LanguageIdLivePipelineOptions,
} from './types';
import type { LanguageIdPipelineHandle } from './streamingTypes';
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

function assertLiveOptions(options: LanguageIdLivePipelineOptions): void {
  if (options?.onSegment != null && typeof options.onSegment !== 'function') {
    throw sdkError(
      LanguageIdErrorCode.INVALID_ARGUMENT,
      `options.onSegment must be a function`
    );
  }
  if (
    options?.onLanguageChanged != null &&
    typeof options.onLanguageChanged !== 'function'
  ) {
    throw sdkError(
      LanguageIdErrorCode.INVALID_ARGUMENT,
      `options.onLanguageChanged must be a function`
    );
  }
}

function mapTextSegmentToLanguageIdEvent(
  textSeg: LiveTextSegment
): LanguageIdSegmentEvent | null {
  const metaLang =
    textSeg.meta &&
    typeof textSeg.meta === 'object' &&
    typeof (textSeg.meta as Record<string, unknown>).__segmentLang === 'string'
      ? (
          (textSeg.meta as Record<string, unknown>).__segmentLang as string
        ).trim()
      : '';
  const lang =
    metaLang || (typeof textSeg.text === 'string' ? textSeg.text.trim() : '');
  if (!lang) return null;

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
  const metaDuration =
    textSeg.meta &&
    typeof textSeg.meta === 'object' &&
    typeof (textSeg.meta as Record<string, unknown>).durationUs === 'number'
      ? ((textSeg.meta as Record<string, unknown>).durationUs as number)
      : undefined;
  const durationUs =
    typeof metaDuration === 'number' && Number.isFinite(metaDuration)
      ? metaDuration
      : Math.max(0, endUs - startUs);

  return {
    segmentIndex: textSeg.segmentIndex,
    startUs,
    endUs,
    durationUs,
    lang,
  };
}

function createLanguageIdPipelineHandle(
  instanceId: string,
  pipelineId: string,
  attachedEngineId: string,
  textOut: LiveTextBufferIdSource,
  onSegment?: (event: LanguageIdSegmentEvent) => void,
  onLanguageChanged?: (event: LanguageChangedEvent) => void
): LanguageIdPipelineHandle {
  let previousLang: string | null = null;
  let unsubEvents: (() => void) | null = null;

  if (onSegment || onLanguageChanged) {
    unsubEvents = subscribeLiveTextBufferEvents(textOut, {
      onSegment: (event) => {
        readLiveTextSegment(event, {
          includeTimestamps: true,
          includeMeta: true,
        })
          .then((segment) => {
            if (!segment) return;
            const mapped = mapTextSegmentToLanguageIdEvent(segment);
            if (!mapped) return;
            onSegment?.(mapped);
            if (
              onLanguageChanged &&
              (previousLang === null || mapped.lang !== previousLang)
            ) {
              onLanguageChanged({
                previousLang,
                currentLang: mapped.lang,
                atUs: mapped.startUs,
                segmentIndex: mapped.segmentIndex,
              });
              previousLang = mapped.lang;
            } else if (previousLang === null) {
              previousLang = mapped.lang;
            }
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
 * Live overload for SLID: attach speech segmentation to `audioIn`, identify
 * language per committed utterance into `textOut` via a native OfflineLivePipelineWorker.
 *
 * Maintainer note: shared base contracts — see docs/internal/live-overload.md.
 * This does not call the STT live pipeline.
 */
export async function identifyLiveOverload(
  instanceId: string,
  audioIn: LiveAudioBufferIdSource,
  textOut: LiveTextBufferIdSource,
  options: LanguageIdLivePipelineOptions
): Promise<LanguageIdPipelineHandle> {
  assertLiveOptions(options);

  if (!isLiveAudioSource(audioIn) || !isLiveTextSource(textOut)) {
    throw sdkError(
      LanguageIdErrorCode.INVALID_ARGUMENT,
      `identify(liveAudio, liveText, options) requires live buffers. ` +
        'For offline identification use identify(OfflineAudio, options?).'
    );
  }

  if (
    options.targetSegmentBuffer != null &&
    !isLiveSegmentSource(options.targetSegmentBuffer)
  ) {
    throw sdkError(
      LanguageIdErrorCode.INVALID_ARGUMENT,
      `options.targetSegmentBuffer must be a live segment buffer (seg_live_*)`
    );
  }

  const { policy } = validateLiveOfflinePipelineOptions({
    featureName: 'spoken language identification',
    domain: 'speech',
    supportedEvaluators: ['speech_energy_silence', 'speech_vad_model'],
    segmentation: options.segmentation,
  });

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
      LanguageIdErrorCode.IDENTIFY_FAILED,
      `segmentation engine did not produce a segment buffer for speech domain`
    );
  }

  let pipelineId: string;
  try {
    const result = await SherpaOnnx.startLanguageIdOfflineLivePipeline(
      instanceId,
      audioInId,
      textOutId,
      {
        attachedSegmentationEngineId: attached.engineId,
        segmentLiveBufferId,
        ...(targetSegmentLiveBufferId != null
          ? { targetSegmentLiveBufferId }
          : {}),
      }
    );
    pipelineId = result.pipelineId;
  } catch (err) {
    await detachSegmentationEngine(attached.engineId, {
      flushFinal: false,
    }).catch(() => undefined);
    throw err;
  }

  return createLanguageIdPipelineHandle(
    instanceId,
    pipelineId,
    attached.engineId,
    textOut,
    options.onSegment,
    options.onLanguageChanged
  );
}
