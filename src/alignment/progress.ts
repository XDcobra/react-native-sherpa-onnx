import type { OrchestrationProgress } from './types';

/** Range of the current part in the input audio. */
export interface AlignmentProgressRange {
  startSample: number;
  endSample: number;
  sampleRate: number;
}

export interface AlignmentProgressSession {
  emitStep(
    currentSegment: number,
    totalSegments: number,
    currentSegmentDurationUs: number,
    range?: AlignmentProgressRange
  ): void;
}

function sampleToUs(sample: number, sampleRate: number): number {
  return Math.round((sample * 1_000_000) / sampleRate);
}

export function createAlignmentProgressSession(
  onProgress: ((progress: OrchestrationProgress) => void) | undefined,
  startedAtMs: number = Date.now()
): AlignmentProgressSession {
  return {
    emitStep(
      currentSegment: number,
      totalSegments: number,
      currentSegmentDurationUs: number,
      range?: AlignmentProgressRange
    ): void {
      if (!onProgress) {
        return;
      }

      const fraction = totalSegments > 0 ? currentSegment / totalSegments : 1;
      onProgress({
        currentSegment,
        totalSegments,
        fraction,
        currentSegmentDurationUs,
        elapsedMs: Date.now() - startedAtMs,
        ...(range != null && range.sampleRate > 0
          ? {
              currentSegmentStartUs: sampleToUs(
                range.startSample,
                range.sampleRate
              ),
              currentSegmentEndUs: sampleToUs(
                range.endSample,
                range.sampleRate
              ),
            }
          : {}),
      });
    },
  };
}
