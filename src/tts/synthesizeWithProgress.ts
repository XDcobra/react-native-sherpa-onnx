import SherpaOnnx from '../NativeSherpaOnnx';
import type { TtsSynthesisProgress } from './types';
import { TtsErrorCode } from './customConfig';
import {
  reportProgress,
  sdkAbortError,
  withNativeOperation,
} from '../pipeline/operationProgress';

function clamp01(value: number): number {
  if (value <= 0) return 0;
  if (value >= 1) return 1;
  return value;
}

export function composeTtsFraction(
  segmentIndex: number,
  segmentCount: number,
  generateFraction: number
): number {
  const n = Math.max(1, segmentCount);
  return clamp01((segmentIndex + clamp01(generateFraction)) / n);
}

/**
 * Emit TTS progress with monotonic fraction.
 */
export function createTtsProgressEmitter(
  onProgress: ((progress: TtsSynthesisProgress) => void) | undefined,
  startedAtMs: number
): (
  partial: Omit<TtsSynthesisProgress, 'elapsedMs' | 'fraction'> & {
    fraction?: number;
    elapsedMs?: number;
  }
) => void {
  let lastFraction = 0;
  return (partial) => {
    if (!onProgress) return;
    const fraction = Math.max(
      lastFraction,
      partial.fraction ??
        composeTtsFraction(
          partial.segmentIndex,
          partial.segmentCount,
          partial.generateFraction
        )
    );
    lastFraction = fraction;
    reportProgress(onProgress, {
      segmentIndex: partial.segmentIndex,
      segmentCount: partial.segmentCount,
      generateFraction: clamp01(partial.generateFraction),
      fraction,
      elapsedMs: partial.elapsedMs ?? Date.now() - startedAtMs,
    });
  };
}

/**
 * Buffer-to-buffer synthesize with optional Sherpa generate progress (0..1).
 * When `onGenerateProgress` or `signal` is set, native receives `operationId`;
 * progress arrives as `ttsGenerateProgress` events correlated by that id.
 *
 * With `signal`, an abort during the native call asks native to stop at the
 * model's next chunk (`cancelTtsSynthesis`); the call then rejects with
 * `TTS_CANCELLED` (`name: 'AbortError'`) and `audioOutBufferId` stays empty.
 *
 * @throws {Error} `TTS_CANCELLED` (`name: 'AbortError'`) — `signal` aborted before or during the call, or the instance was destroyed or re-created during the run.
 */
export async function synthesizeTtsWithProgress(
  instanceId: string,
  textInBufferId: string,
  audioOutBufferId: string,
  nativeOptions: Record<string, unknown> | undefined,
  onGenerateProgress?: (generateFraction: number) => void,
  signal?: AbortSignal
): Promise<void> {
  if (signal?.aborted) throw sdkAbortError(TtsErrorCode.CANCELLED);
  if (!onGenerateProgress && !signal) {
    await SherpaOnnx.synthesizeTts(
      instanceId,
      textInBufferId,
      audioOutBufferId,
      nativeOptions
    );
    return;
  }

  let last = 0;
  const report = (raw: number) => {
    if (!onGenerateProgress) return;
    const next = Math.max(last, clamp01(raw));
    if (next === last && next !== 0) {
      return;
    }
    last = next;
    reportProgress(onGenerateProgress, next);
  };

  await withNativeOperation<number, void>({
    prefix: 'tts_gen',
    signal,
    // Native stops at the model's next chunk; the call then rejects like any aborted run.
    cancelledCode: TtsErrorCode.CANCELLED,
    abortedSignalWins: true,
    eventName: 'ttsGenerateProgress',
    mapEvent: (raw, operationId) => {
      const event = raw as { operationId?: string; progress?: number } | null;
      if (
        event?.operationId !== operationId ||
        typeof event.progress !== 'number' ||
        !Number.isFinite(event.progress)
      ) {
        return null;
      }
      return event.progress;
    },
    // Subscribed only when the caller wants generate progress.
    onProgress: onGenerateProgress ? report : undefined,
    cancel: (operationId) => SherpaOnnx.cancelTtsSynthesis(operationId),
    run: async (operationId) => {
      report(0);
      await SherpaOnnx.synthesizeTts(
        instanceId,
        textInBufferId,
        audioOutBufferId,
        {
          ...(nativeOptions ?? {}),
          operationId,
        }
      );
      report(1);
    },
  });
}
