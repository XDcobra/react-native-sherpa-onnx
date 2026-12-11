import { NativeEventEmitter, NativeModules } from 'react-native';
import type { OrchestrationProgress } from '../pipeline/offlineOrchestrator';

let separationProgressOpCounter = 0;

/** Operation id that ties the native `separationProgress` events to one run. */
export function nextSeparationProgressOperationId(): string {
  return `sep_${Date.now()}_${++separationProgressOpCounter}`;
}

/**
 * Forwards native `separationProgress` events of one run (matched by
 * `operationId`) to `onProgress`. `currentSegment` / `totalSegments` are
 * upstream's chunk counts (UVR chunks, Spleeter 512-frame chunks); the fraction
 * never goes back and stays below 1 (only the final whole-run event reports 1). `lastTotal()` is the chunk count of the last event (1 when
 * none arrived).
 */
export function subscribeSeparationProgress(
  operationId: string,
  startedAtMs: number,
  onProgress: (progress: OrchestrationProgress) => void
): { remove(): void; lastTotal(): number } {
  let last = 0;
  let lastTotal = 1;
  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  const subscription = emitter.addListener(
    'separationProgress',
    (event: { operationId?: string; done?: number; total?: number }) => {
      if (event?.operationId !== operationId) return;
      if (
        typeof event.done !== 'number' ||
        typeof event.total !== 'number' ||
        !Number.isFinite(event.done) ||
        !Number.isFinite(event.total) ||
        event.total <= 0
      ) {
        return;
      }
      const total = Math.trunc(event.total);
      const done = Math.min(total, Math.max(0, Math.trunc(event.done)));
      // Below 1: the whole-run end event is the only one that reports 1.
      const fraction = Math.max(last, (done / total) * 0.99);
      last = fraction;
      lastTotal = total;
      try {
        onProgress({
          currentSegment: done,
          totalSegments: total,
          fraction,
          currentSegmentDurationUs: 0,
          elapsedMs: Date.now() - startedAtMs,
        });
      } catch {
        // Errors thrown by the callback are ignored.
      }
    }
  );
  return {
    remove: () => subscription.remove(),
    lastTotal: () => lastTotal,
  };
}
