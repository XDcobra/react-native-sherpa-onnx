import { reportProgress } from '../pipeline/operationProgress';
import type { OrchestrationProgress } from './types';
import { samplesToUs } from '../pipeline/time';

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
      reportProgress(onProgress, {
        currentSegment,
        totalSegments,
        fraction,
        currentSegmentDurationUs,
        elapsedMs: Date.now() - startedAtMs,
        ...(range != null && range.sampleRate > 0
          ? {
              currentSegmentStartUs: samplesToUs(
                range.startSample,
                range.sampleRate
              ),
              currentSegmentEndUs: samplesToUs(
                range.endSample,
                range.sampleRate
              ),
            }
          : {}),
      });
    },
  };
}
