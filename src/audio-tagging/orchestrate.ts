import SherpaOnnx, {
  type AudioTaggingProcessNativeResult,
} from '../NativeSherpaOnnx';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import { segmentOfflineBuffer } from '../segment';
import { validateSegmentationConfig } from '../segment/validation';
import {
  appendLiveSegment,
  createEmptyLiveSegmentBuffer,
  finalizeLiveSegmentBuffer,
  getOfflineSegmentBufferSegments,
  populateOfflineSegmentBufferIfEmpty,
  releasePipelineSegmentBuffer,
  resolveOfflineSegmentBufferId,
} from '../segmentbuffer';
import type { SegmentMeta } from '../segmentbuffer/types';
import { sdkError } from '../sdkError';
import {
  AudioTaggingErrorCode,
  DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
  type AudioTaggingEvent,
  type AudioTaggingResult,
  type AudioTaggingSegmentEvent,
  type AudioTaggingTagOptions,
  type SegmentedAudioTaggingResult,
} from './types';

export function collectSpeechSpans(segments: SegmentMeta[]): SegmentMeta[] {
  return segments.filter(
    (seg) =>
      seg.kind === 'speech' &&
      Number.isFinite(seg.startSample) &&
      Number.isFinite(seg.endSample) &&
      seg.endSample > seg.startSample
  );
}

/** Length of a speech span in µs (its `durationUs`, else from its samples). */
export function spanDurationUs(span: SegmentMeta): number {
  if (span.durationUs != null && span.durationUs > 0) {
    return span.durationUs;
  }
  const sampleRate = span.sampleRate;
  if (sampleRate > 0) {
    return Math.round(
      ((span.endSample - span.startSample) * 1_000_000) / sampleRate
    );
  }
  return 0;
}

/**
 * The native result of one tag call. `topK` is the effective top-K the engine used (the call's own
 * or the engine default, read under the compute lease): the native layer always reports it, so a
 * result without it is a broken native answer, never papered over with a guessed number.
 */
export function normalizeAudioTaggingNativeResult(
  res: AudioTaggingProcessNativeResult | null | undefined
): AudioTaggingResult {
  const events: AudioTaggingEvent[] = [];
  const raw = res?.events;
  if (Array.isArray(raw)) {
    for (const item of raw) {
      if (item == null || typeof item !== 'object') continue;
      const name = typeof item.name === 'string' ? item.name : '';
      const index =
        typeof item.index === 'number' && Number.isFinite(item.index)
          ? item.index
          : 0;
      const prob =
        typeof item.prob === 'number' && Number.isFinite(item.prob)
          ? item.prob
          : 0;
      events.push({ name, index, prob });
    }
  }
  if (typeof res?.topK !== 'number') {
    throw sdkError(
      AudioTaggingErrorCode.TAG_FAILED,
      'The native audio tagging result carries no effective topK'
    );
  }
  const primary = events.length > 0 ? events[0] : undefined;
  return {
    events,
    ...(primary !== undefined ? { primary } : {}),
    audioDurationUs:
      typeof res?.audioDurationUs === 'number'
        ? Math.round(res.audioDurationUs)
        : 0,
    elapsedMs: typeof res?.elapsedMs === 'number' ? res.elapsedMs : 0,
    topK: res.topK,
  };
}

export async function runOfflineAudioTaggingSegmentation(
  instanceId: string,
  audioIn: OfflineAudioBufferIdSource,
  options?: AudioTaggingTagOptions
): Promise<SegmentedAudioTaggingResult> {
  const audioBufferId = resolvePipelineAudioBufferId(audioIn);
  const segmentation = validateSegmentationConfig({
    mode: options?.segmentation?.mode,
    policy: options?.segmentation?.policy,
    featureName: 'audio tagging',
    domain: 'speech',
    supportsManual: false,
    defaultPolicy: DEFAULT_AUDIO_TAGGING_SEGMENTATION_POLICY,
    // continuous_frames is streaming-only in segmentOfflineBuffer.
    supportedEvaluators: ['speech_energy_silence'],
  });

  const targetSegmentBufferId = options?.targetSegmentBuffer
    ? resolveOfflineSegmentBufferId(options.targetSegmentBuffer)
    : null;

  const topK =
    options?.topK !== undefined && Number.isFinite(options.topK)
      ? options.topK
      : null;
  const signal = options?.signal;

  throwIfOrchestrationAborted(signal);
  const t0 = Date.now();
  const segRef = await segmentOfflineBuffer(
    audioBufferId,
    segmentation.policy!
  );

  let stagingLiveBufferId: string | null = null;
  try {
    const rawSegments = await getOfflineSegmentBufferSegments(
      segRef.segmentBufferId
    );
    const spans = collectSpeechSpans(rawSegments);
    throwIfOrchestrationAborted(signal);

    if (targetSegmentBufferId != null) {
      const staging = await createEmptyLiveSegmentBuffer({
        sourceAudioBufferId: audioBufferId,
        spooling: { mode: 'on' },
      });
      stagingLiveBufferId = staging.bufferId;
    }

    const segments: AudioTaggingSegmentEvent[] = [];

    for (let i = 0; i < spans.length; i++) {
      throwIfOrchestrationAborted(signal);
      const span = spans[i]!;
      const durationUs = spanDurationUs(span);
      const sampleRate = span.sampleRate > 0 ? span.sampleRate : 16000;
      const startUs = Math.round((span.startSample * 1_000_000) / sampleRate);
      const endUs = Math.round((span.endSample * 1_000_000) / sampleRate);

      options?.onProgress?.({
        currentSegment: i,
        totalSegments: spans.length,
        fraction: spans.length > 0 ? i / spans.length : 1,
        currentSegmentDurationUs: durationUs,
        elapsedMs: Date.now() - t0,
        currentSegmentStartUs: startUs,
        currentSegmentEndUs: endUs,
      });

      const nativeRes = await SherpaOnnx.tagAudioOffline(
        instanceId,
        audioBufferId,
        topK,
        span.startSample,
        span.endSample
      );
      const result = normalizeAudioTaggingNativeResult(nativeRes);

      const event: AudioTaggingSegmentEvent = {
        segmentIndex: i,
        segmentCount: spans.length,
        startUs,
        endUs,
        durationUs,
        result,
      };
      segments.push(event);
      options?.onSegment?.(event);

      if (stagingLiveBufferId != null) {
        await appendLiveSegment(stagingLiveBufferId, {
          kind: 'speech',
          sourceAudioBufferId: audioBufferId,
          startSample: span.startSample,
          endSample: span.endSample,
          sampleRate,
          durationUs,
          ...(span.confidence != null ? { confidence: span.confidence } : {}),
          payload: {
            source: 'audioTagging',
            ...(result.primary?.name != null
              ? { primaryName: result.primary.name }
              : {}),
            events: result.events.map((e) => ({
              name: e.name,
              index: e.index,
              prob: e.prob,
            })),
          },
        });
      }
    }

    if (stagingLiveBufferId != null && targetSegmentBufferId != null) {
      await finalizeLiveSegmentBuffer(stagingLiveBufferId);
      await populateOfflineSegmentBufferIfEmpty(
        targetSegmentBufferId,
        stagingLiveBufferId
      );
    }

    return {
      segments,
      totalSegments: spans.length,
      processingTimeMs: Date.now() - t0,
    };
  } finally {
    if (segRef?.segmentBufferId) {
      try {
        await releasePipelineSegmentBuffer(segRef.segmentBufferId);
      } catch {
        // Best-effort cleanup
      }
    }
    if (stagingLiveBufferId != null) {
      try {
        await releasePipelineSegmentBuffer(stagingLiveBufferId);
      } catch {
        // Best-effort cleanup
      }
    }
  }
}
