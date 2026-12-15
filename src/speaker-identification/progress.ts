import { reportProgress } from '../pipeline/operationProgress';
import type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';

export interface SpeakerIdentificationProgressSession {
  emitStep(
    currentSegment: number,
    totalSegments: number,
    currentSegmentDurationUs: number
  ): void;
}

export function createSpeakerIdentificationProgressSession(
  onProgress: ((progress: OrchestrationProgress) => void) | undefined,
  startedAtMs: number = Date.now()
): SpeakerIdentificationProgressSession {
  return {
    emitStep(
      currentSegment: number,
      totalSegments: number,
      currentSegmentDurationUs: number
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
      });
    },
  };
}
