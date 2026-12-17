import { reportProgress } from '../pipeline/operationProgress';
import { callDataConsumer } from '../pipeline/consumerCallback';
import { dispatchSafely } from '../utils/dispatchSafely';
import SherpaOnnx, {
  type LanguageIdLabelNativeResult,
} from '../NativeSherpaOnnx';
import { resolveOfflineRunAudioBufferId } from '../audiobuffer/offlineRunId';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import { throwIfOrchestrationAborted } from '../pipeline/cancellation';
import { segmentOfflineBuffer } from '../segment';
import { validateSegmentationConfig } from '../segment/validation';
import {
  appendLiveSegment,
  createEmptyOfflineSegmentBuffer,
  createEmptyLiveSegmentBuffer,
  finalizeLiveSegmentBuffer,
  getOfflineSegmentBufferSegments,
  releasePipelineSegmentBuffer,
} from '../segmentbuffer';
import { populateOfflineSegmentBufferIfEmpty } from '../segmentbuffer/populateOfflineSegmentBuffer';
import { resolveOfflineSegmentBufferId } from '../segmentbuffer/ids';
import type {
  OfflineSegmentBufferIdSource,
  SegmentMeta,
} from '../segmentbuffer/types';
import {
  DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY,
  type LanguageIdLabelOptions,
  type LanguageIdSegmentEntry,
  type LanguageIdOptions,
  type LanguageSwitchEntry,
  type LanguageIdLabelResult,
  type SegmentedLanguageIdResult,
} from './types';
import { samplesToUs, spanDurationUs } from '../pipeline/time';

// Neither a Java HashMap nor an NSDictionary guarantees insertion order across
// the bridge. Each language first appears in the switch timeline in speech order.
function orderedDistribution(result: LanguageIdLabelNativeResult) {
  const fractions = result.distribution as Record<string, number>;
  const ordered: Record<string, number> = {};
  for (const { to } of result.switches) {
    const fraction = fractions[to];
    if (typeof fraction === 'number') ordered[to] = fraction;
  }
  return ordered;
}

export function collectSpeechSpans(segments: SegmentMeta[]): SegmentMeta[] {
  return segments.filter(
    (seg) =>
      seg.kind === 'speech' &&
      Number.isFinite(seg.startSample) &&
      Number.isFinite(seg.endSample) &&
      seg.endSample > seg.startSample
  );
}

export interface EvaluatedSpan {
  span: SegmentMeta;
  lang: string;
}

export function computeLanguageTimelineAndDistribution(
  evaluatedSpans: EvaluatedSpan[]
): {
  dominantLanguage: string;
  distribution: Record<string, number>;
  switches: LanguageSwitchEntry[];
  segments: LanguageIdSegmentEntry[];
} {
  const segments: LanguageIdSegmentEntry[] = [];
  const switches: LanguageSwitchEntry[] = [];
  const durationByLang: Record<string, number> = {};
  let totalSpeechDurationUs = 0;
  let previousLang: string | null = null;

  for (let i = 0; i < evaluatedSpans.length; i++) {
    const { span, lang } = evaluatedSpans[i]!;
    const sampleRate = span.sampleRate > 0 ? span.sampleRate : 16000;
    const startUs = samplesToUs(span.startSample, sampleRate);
    const endUs = samplesToUs(span.endSample, sampleRate);
    const durationUs = spanDurationUs(span);

    segments.push({
      segmentIndex: i,
      startUs,
      endUs,
      durationUs,
      lang,
    });

    if (lang && lang.trim().length > 0) {
      const cleanLang = lang.trim();
      durationByLang[cleanLang] = (durationByLang[cleanLang] ?? 0) + durationUs;
      totalSpeechDurationUs += durationUs;

      if (previousLang === null || cleanLang !== previousLang) {
        switches.push({
          atUs: startUs,
          from: previousLang,
          to: cleanLang,
          segmentIndex: i,
        });
        previousLang = cleanLang;
      }
    }
  }

  let dominantLanguage = '';
  let maxDuration = -1;
  const distribution: Record<string, number> = {};

  if (totalSpeechDurationUs > 0) {
    for (const [langKey, dur] of Object.entries(durationByLang)) {
      if (dur > maxDuration) {
        maxDuration = dur;
        dominantLanguage = langKey;
      }
      distribution[langKey] =
        Math.round((dur / totalSpeechDurationUs) * 10000) / 10000;
    }
  }

  return {
    dominantLanguage,
    distribution,
    switches,
    segments,
  };
}

/** True when the call has callbacks or a signal and must run span by span. */
function needsSpanLoop(
  options: LanguageIdOptions | LanguageIdLabelOptions | undefined
): boolean {
  return (
    typeof options?.onProgress === 'function' ||
    typeof options?.onSegment === 'function' ||
    typeof options?.onLanguageChanged === 'function' ||
    options?.signal != null
  );
}

export async function runOfflineLanguageIdSegmentation(
  instanceId: string,
  audioIn: OfflineAudioBufferIdSource,
  options?: LanguageIdOptions
): Promise<SegmentedLanguageIdResult> {
  const audioBufferId = resolveOfflineRunAudioBufferId(audioIn);
  const segmentation = validateSegmentationConfig({
    mode: options?.segmentation?.mode,
    policy: options?.segmentation?.policy,
    featureName: 'spoken language identification',
    domain: 'speech',
    supportsManual: false,
    defaultPolicy: DEFAULT_LANGUAGE_ID_SEGMENTATION_POLICY,
  });

  const targetSegmentBufferId = options?.targetSegmentBuffer
    ? resolveOfflineSegmentBufferId(options.targetSegmentBuffer)
    : null;

  const signal = options?.signal;
  throwIfOrchestrationAborted(signal);
  const t0 = Date.now();
  const segRef = await segmentOfflineBuffer(
    audioBufferId,
    segmentation.policy!
  );

  // Fast path: without callbacks or signal, label all spans in one native call.
  // A signal needs the per-span JS loop below so it can stop between spans.
  if (!needsSpanLoop(options)) {
    let tempTargetBufferId: string | null = null;
    try {
      const outBufferId =
        targetSegmentBufferId ??
        (tempTargetBufferId = (
          await createEmptyOfflineSegmentBuffer({
            sourceAudioBufferId: audioBufferId,
          })
        ).bufferId);

      const nativeRes = await SherpaOnnx.labelLanguageIdOfflineSegments(
        instanceId,
        audioBufferId,
        segRef.segmentBufferId,
        outBufferId
      );

      return {
        dominantLanguage: nativeRes.dominantLanguage,
        distribution: orderedDistribution(nativeRes),
        switches: nativeRes.switches,
        segments: nativeRes.segments,
        totalSegments: nativeRes.labeledCount,
        processingTimeMs: Date.now() - t0,
      };
    } finally {
      if (tempTargetBufferId != null) {
        try {
          await releasePipelineSegmentBuffer(tempTargetBufferId);
        } catch {
          // Best-effort cleanup
        }
      }
      if (segRef?.segmentBufferId) {
        try {
          await releasePipelineSegmentBuffer(segRef.segmentBufferId);
        } catch {
          // Best-effort cleanup
        }
      }
    }
  }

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

    const evaluatedSpans: EvaluatedSpan[] = [];
    let previousLang: string | null = null;

    for (let i = 0; i < spans.length; i++) {
      throwIfOrchestrationAborted(signal);
      const span = spans[i]!;
      const durationUs = spanDurationUs(span);
      const sampleRate = span.sampleRate > 0 ? span.sampleRate : 16000;
      const startUs = samplesToUs(span.startSample, sampleRate);
      const endUs = samplesToUs(span.endSample, sampleRate);

      reportProgress(options?.onProgress, {
        currentSegment: i,
        totalSegments: spans.length,
        fraction: spans.length > 0 ? i / spans.length : 1,
        currentSegmentDurationUs: durationUs,
        currentSegmentStartUs: startUs,
        currentSegmentEndUs: endUs,
        elapsedMs: Date.now() - t0,
      });

      const res = await SherpaOnnx.identifyLanguageOffline(
        instanceId,
        audioBufferId,
        span.startSample,
        span.endSample
      );
      const lang = typeof res.lang === 'string' ? res.lang.trim() : '';

      evaluatedSpans.push({ span, lang });

      callDataConsumer('onSegment', options?.onSegment, {
        segmentIndex: i,
        totalSegments: spans.length,
        startUs,
        endUs,
        durationUs,
        lang,
      });

      if (lang && (previousLang === null || lang !== previousLang)) {
        if (options?.onLanguageChanged) {
          dispatchSafely(options.onLanguageChanged, {
            previousLang,
            currentLang: lang,
            atUs: startUs,
            segmentIndex: i,
          });
        }
        previousLang = lang;
      }

      if (stagingLiveBufferId != null) {
        await appendLiveSegment(stagingLiveBufferId, {
          kind: 'speech',
          sourceAudioBufferId: audioBufferId,
          startSample: span.startSample,
          endSample: span.endSample,
          sampleRate,
          durationUs,
          ...(span.confidence != null ? { confidence: span.confidence } : {}),
          payload: { source: 'languageId', lang },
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

    const stats = computeLanguageTimelineAndDistribution(evaluatedSpans);

    return {
      dominantLanguage: stats.dominantLanguage,
      distribution: stats.distribution,
      switches: stats.switches,
      segments: stats.segments,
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

export async function runOfflineLanguageIdLabeling(
  instanceId: string,
  audioIn: OfflineAudioBufferIdSource,
  segmentsIn: OfflineSegmentBufferIdSource,
  segmentsOut: OfflineSegmentBufferIdSource,
  options?: LanguageIdLabelOptions
): Promise<LanguageIdLabelResult> {
  const audioBufferId = resolveOfflineRunAudioBufferId(audioIn);
  const segmentsInId = resolveOfflineSegmentBufferId(segmentsIn);
  const segmentsOutId = resolveOfflineSegmentBufferId(segmentsOut);
  const signal = options?.signal;
  throwIfOrchestrationAborted(signal);

  // Fast path: without callbacks or signal, label all spans in one native call.
  // A signal needs the per-span JS loop below so it can stop between spans.
  if (!needsSpanLoop(options)) {
    const nativeRes = await SherpaOnnx.labelLanguageIdOfflineSegments(
      instanceId,
      audioBufferId,
      segmentsInId,
      segmentsOutId
    );
    return {
      labeledCount: nativeRes.labeledCount,
      dominantLanguage: nativeRes.dominantLanguage,
      distribution: orderedDistribution(nativeRes),
      switches: nativeRes.switches,
    };
  }

  const rawSegments = await getOfflineSegmentBufferSegments(segmentsInId);
  const spans = collectSpeechSpans(rawSegments);
  throwIfOrchestrationAborted(signal);

  if (spans.length === 0) {
    return {
      labeledCount: 0,
      dominantLanguage: '',
      distribution: {},
      switches: [],
    };
  }

  const t0 = Date.now();
  let stagingLiveBufferId: string | null = null;

  try {
    const staging = await createEmptyLiveSegmentBuffer({
      sourceAudioBufferId: audioBufferId,
      spooling: { mode: 'on' },
    });
    stagingLiveBufferId = staging.bufferId;

    const evaluatedSpans: EvaluatedSpan[] = [];
    let previousLang: string | null = null;

    for (let i = 0; i < spans.length; i++) {
      throwIfOrchestrationAborted(signal);
      const span = spans[i]!;
      const durationUs = spanDurationUs(span);
      const sampleRate = span.sampleRate > 0 ? span.sampleRate : 16000;
      const startUs = samplesToUs(span.startSample, sampleRate);
      const endUs = samplesToUs(span.endSample, sampleRate);

      reportProgress(options?.onProgress, {
        currentSegment: i,
        totalSegments: spans.length,
        fraction: i / spans.length,
        currentSegmentDurationUs: durationUs,
        currentSegmentStartUs: startUs,
        currentSegmentEndUs: endUs,
        elapsedMs: Date.now() - t0,
      });

      const res = await SherpaOnnx.identifyLanguageOffline(
        instanceId,
        audioBufferId,
        span.startSample,
        span.endSample
      );
      const lang = typeof res.lang === 'string' ? res.lang.trim() : '';

      evaluatedSpans.push({ span, lang });

      await appendLiveSegment(stagingLiveBufferId, {
        kind: 'speech',
        sourceAudioBufferId: audioBufferId,
        startSample: span.startSample,
        endSample: span.endSample,
        sampleRate,
        durationUs,
        ...(span.confidence != null ? { confidence: span.confidence } : {}),
        payload: { source: 'languageId', lang },
      });

      callDataConsumer('onSegment', options?.onSegment, {
        segmentIndex: i,
        totalSegments: spans.length,
        startUs,
        endUs,
        durationUs,
        lang,
      });

      if (lang && (previousLang === null || lang !== previousLang)) {
        if (options?.onLanguageChanged) {
          dispatchSafely(options.onLanguageChanged, {
            previousLang,
            currentLang: lang,
            atUs: startUs,
            segmentIndex: i,
          });
        }
        previousLang = lang;
      }
    }

    await finalizeLiveSegmentBuffer(stagingLiveBufferId);
    await populateOfflineSegmentBufferIfEmpty(
      segmentsOutId,
      stagingLiveBufferId
    );

    const stats = computeLanguageTimelineAndDistribution(evaluatedSpans);

    return {
      labeledCount: spans.length,
      dominantLanguage: stats.dominantLanguage,
      distribution: stats.distribution,
      switches: stats.switches,
    };
  } finally {
    if (stagingLiveBufferId != null) {
      try {
        await releasePipelineSegmentBuffer(stagingLiveBufferId);
      } catch {
        // Best-effort cleanup
      }
    }
  }
}
