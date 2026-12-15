/**
 * Sample/frame <-> microsecond helpers. Samples/frames -> µs floors to whole µs, exactly as the
 * native buffers compute `durationUs` and segment times, so JS-side spans, progress and metadata
 * agree with native to the microsecond. µs -> frames rounds to the nearest frame.
 */

/** Whole µs of a sample position (floor). 0 for a non-positive rate. */
export function samplesToUs(samples: number, sampleRate: number): number {
  return sampleRate > 0 ? Math.floor((samples * 1_000_000) / sampleRate) : 0;
}

/** Whole µs of a frame position (floor); same as {@link samplesToUs} for interleaved-frame counts. */
export function framesToUs(frames: number, sampleRate: number): number {
  return samplesToUs(frames, sampleRate);
}

/** Nearest frame of a µs position. */
export function usToFrames(us: number, sampleRate: number): number {
  return Math.round((us * sampleRate) / 1_000_000);
}

/** The fields {@link spanDurationUs} reads from a segment. */
export type SpanTiming = {
  startSample: number;
  endSample: number;
  sampleRate: number;
  durationUs?: number;
};

/** Span length in µs: the span's own `durationUs` when positive, else derived from its samples. */
export function spanDurationUs(span: SpanTiming): number {
  if (
    typeof span.durationUs === 'number' &&
    Number.isFinite(span.durationUs) &&
    span.durationUs > 0
  ) {
    return span.durationUs;
  }
  return samplesToUs(span.endSample - span.startSample, span.sampleRate);
}
