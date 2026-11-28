/**
 * sherpa-onnx reports speaker turns in float seconds; the public result is µs.
 * This is the one place the seconds enter (offline diarize, recluster, streaming feed / flush).
 */
export function diarizationSpansToUs<
  T extends { start: number; end: number; speaker: number; confidence?: number }
>(
  segments: readonly T[]
): Array<{
  startUs: number;
  endUs: number;
  speaker: number;
  confidence?: number;
}> {
  return segments.map((s) => ({
    startUs: Math.round(s.start * 1_000_000),
    endUs: Math.round(s.end * 1_000_000),
    speaker: s.speaker,
    ...(typeof s.confidence === 'number' ? { confidence: s.confidence } : {}),
  }));
}
