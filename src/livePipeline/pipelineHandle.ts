import { nativeErrorCode } from '../nativeBridge/nativeErrors';
import SherpaOnnx from '../NativeSherpaOnnx';
import { PipelineErrorCode } from '../errors/commonErrorCodes';
import { sdkError } from '../sdkError';
import {
  createStreamingPipelineCompletionPromise,
  settlePendingCompletionAfterStop,
} from '../audiobuffer/streamingPipelineCompletion';
import {
  markPipelineCompletionHandled,
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
} from '../audiobuffer/streamingPipelineControl';
import type {
  StreamingPipelineCompletion,
  StreamingPipelineCompletionReason,
  StreamingPipelineStatus,
} from '../audiobuffer/streamingPipelineTypes';
import { detachSegmentationEngine } from '../segment';

/**
 * Safety net of `stop()`: after a successful native stop the handle waits for the native
 * completion. When none arrives within this time (the event was dropped, for example while the
 * JS bridge reloaded) it asks the native status once.
 */
export const STOP_COMPLETION_CHECK_MS = 10_000;

/**
 * How many status checks in a row (one per {@link STOP_COMPLETION_CHECK_MS}) may fail before
 * `stop()` gives up. While the status answers that the pipeline still runs (a long last step of a
 * native model can legitimately delay the end), `stop()` keeps waiting for the completion.
 */
export const STOP_COMPLETION_MAX_CHECKS = 3;

/** Why the shared cleanup runs: the completion reason, or `'reject'` (a failed `stop()`, a rejected `completed`). */
export type LivePipelineCleanupReason =
  | StreamingPipelineCompletionReason
  | 'reject';

/**
 * The one `flushFinal` policy of the segmentation detach. "stop = cancel + detach, flush =
 * detach(flushFinal: true) + drain": the last open segment is committed only when the pipeline
 * ended by itself (`'completed'`, `'outputFinalized'`: its input ended or its output was
 * finalized). A stopped pipeline (`'stopped'`, a stop is a cancel) and a failed one (`'error'`, a
 * rejected `completed`, a failed `stop()`) drop it: a cancelled run has no use for a half
 * segment, and after a failure the pipeline cannot process it.
 */
export function defaultFlushFinalFor(
  reason: LivePipelineCleanupReason
): boolean {
  return reason === 'completed' || reason === 'outputFinalized';
}

/** What every live / streaming pipeline handle offers (`StreamingPipelineHandle` with the owning instance). */
export type LivePipelineHandle<
  TCompletion = StreamingPipelineCompletion,
  TStatus = StreamingPipelineStatus
> = {
  readonly instanceId: string;
  readonly pipelineId: string;
  readonly completed: Promise<TCompletion>;
  stop(): Promise<void>;
  flush(): Promise<void>;
  reset(): Promise<void>;
  getStatus(): Promise<TStatus>;
};

export type CreateLivePipelineHandleOptions<
  TCompletion = StreamingPipelineCompletion,
  TStatus = StreamingPipelineStatus
> = {
  instanceId: string;
  pipelineId: string;
  /** Segmentation engine attached for this pipeline: detached on every terminal path. */
  attachedEngineId?: string;
  /** `flushFinal` of that detach. Default: {@link defaultFlushFinalFor}. */
  flushFinalFor?: (reason: LivePipelineCleanupReason) => boolean;
  /**
   * The completion promise. Default: the native completion of `pipelineId`
   * (`createStreamingPipelineCompletionPromise`). A module with its own completion value passes it.
   */
  completed?: Promise<TCompletion>;
  /**
   * The natives of a module whose pipelines do not use the shared streaming-pipeline natives
   * (the VAD pipeline). All four go together. Default: the shared natives.
   */
  natives?: {
    stop: (pipelineId: string) => Promise<void>;
    flush: (pipelineId: string) => Promise<void>;
    reset: (pipelineId: string) => Promise<void>;
    getStatus: (pipelineId: string) => Promise<TStatus>;
  };
  /** Runs at the start of `stop()`, before the native stop. */
  beforeStop?: () => void;
  /**
   * Unsubscribes (event listeners, for example an `onSegment` callback): each is called once,
   * at the start of the cleanup, that is when the pipeline has ended (its completion), not when
   * `stop()` returns, so the events of the tail of the pipeline still arrive.
   */
  removeListeners?: Array<() => void>;
  /**
   * Module side effects of the cleanup (clear the engine's active pipeline, finalize an output).
   * Runs once, after the listeners are removed and the segmentation engine is detached.
   */
  onCleanup?: (context: {
    flushFinal: boolean;
    reason: LivePipelineCleanupReason;
  }) => void | Promise<void>;
};

/**
 * @internal the one pipeline handle of every live and streaming pipeline.
 *
 * The cleanup runs once, in this order: listeners removed, the attached segmentation engine
 * detached, `onCleanup`. It starts on the first terminal path: the pipeline completes (also
 * after a successful `stop()`, which waits for that completion), `completed` rejects, or
 * `stop()` fails (then at once, no completion is to be expected). It never leaves an attached
 * engine behind. `onCleanup` must not call the engine's `destroy()`: the destroy stops this
 * pipeline and waits for its completion, which waits for the cleanup. `completed` is marked
 * as handled, so a failed pipeline whose handle nobody awaits raises no unhandled rejection.
 *
 * `stop()` never waits forever for a completion that was lost: after
 * {@link STOP_COMPLETION_CHECK_MS} without one it asks the native status; a pipeline that is not
 * running (or unknown) ends as `'stopped'` (the pending completion is settled from the status and
 * the cleanup runs), a pipeline that still runs is waited for (one status check per interval). Only
 * when the status cannot be read {@link STOP_COMPLETION_MAX_CHECKS} times in a row does `stop()` run
 * the cleanup (reason `'reject'`) and reject with `PIPELINE_STOP_FAILED`.
 */
export function createLivePipelineHandle(
  options: CreateLivePipelineHandleOptions
): LivePipelineHandle;
/** A module with its own completion value and controls (the VAD pipeline). */
export function createLivePipelineHandle<TCompletion, TStatus>(
  options: CreateLivePipelineHandleOptions<TCompletion, TStatus> & {
    completed: Promise<TCompletion>;
  }
): LivePipelineHandle<TCompletion, TStatus>;
export function createLivePipelineHandle<TCompletion, TStatus>(
  options: CreateLivePipelineHandleOptions<TCompletion, TStatus>
): LivePipelineHandle<TCompletion, TStatus> {
  const { instanceId, pipelineId, attachedEngineId, natives } = options;
  const flushFinalFor = options.flushFinalFor ?? defaultFlushFinalFor;
  const reasonOf = (
    completion: TCompletion
  ): StreamingPipelineCompletionReason =>
    (completion as { reason?: StreamingPipelineCompletionReason } | null)
      ?.reason ?? 'completed';

  let cleanup: Promise<void> | undefined;
  const runCleanup = (reason: LivePipelineCleanupReason): Promise<void> => {
    cleanup ??= (async () => {
      for (const remove of options.removeListeners ?? []) {
        try {
          remove();
        } catch {
          // A listener that is already gone must not block the cleanup.
        }
      }
      const flushFinal = flushFinalFor(reason);
      if (attachedEngineId) {
        // Best effort: the detach must not mask how the pipeline ended.
        await detachSegmentationEngine(attachedEngineId, { flushFinal }).catch(
          () => undefined
        );
      }
      if (options.onCleanup) {
        try {
          await options.onCleanup({ flushFinal, reason });
        } catch {
          // Best effort, like the detach.
        }
      }
    })();
    return cleanup;
  };

  const native =
    options.completed ??
    (createStreamingPipelineCompletionPromise(
      pipelineId
    ) as unknown as Promise<TCompletion>);
  const completed = markPipelineCompletionHandled(
    native.then(
      async (completion) => {
        await runCleanup(reasonOf(completion));
        return completion;
      },
      async (error: unknown) => {
        await runCleanup('reject');
        throw error;
      }
    )
  );

  const readStatus = (): Promise<TStatus> =>
    natives
      ? natives.getStatus(pipelineId)
      : (SherpaOnnx.getStreamingPipelineStatus(
          pipelineId
        ) as unknown as Promise<TStatus>);

  /** True once `completed` settled (resolved or rejected) or the interval ran out (false). */
  const settledWithin = (ms: number): Promise<boolean> =>
    new Promise<boolean>((resolve) => {
      const timer = setTimeout(() => resolve(false), ms);
      const done = () => {
        clearTimeout(timer);
        resolve(true);
      };
      completed.then(done, done);
    });

  const awaitCompletionAfterStop = async (): Promise<void> => {
    let failedChecks = 0;
    while (failedChecks < STOP_COMPLETION_MAX_CHECKS) {
      if (await settledWithin(STOP_COMPLETION_CHECK_MS)) return;
      let status: TStatus | null = null;
      let running = true;
      try {
        status = await readStatus();
        running =
          (status as { isRunning?: boolean } | null)?.isRunning !== false;
        // The native side answers and the pipeline still runs (a long last native step):
        // keep waiting for its completion, it will come.
        failedChecks = 0;
      } catch (error) {
        // An unknown pipeline is a finished one; any other failure of the check says nothing.
        const code = nativeErrorCode(error);
        running = !(code !== undefined && code.endsWith('PIPELINE_NOT_FOUND'));
        if (running) failedChecks += 1;
      }
      if (!running) {
        // Ended, but its completion never reached JS: settle it from the status (the shared
        // completion, also the one a module's own `completed` is built on), then clean up.
        settlePendingCompletionAfterStop(
          pipelineId,
          status as Partial<StreamingPipelineStatus> | null
        );
        await runCleanup('stopped');
        return;
      }
    }
    await runCleanup('reject');
    throw sdkError(
      PipelineErrorCode.STOP_FAILED,
      `Pipeline ${pipelineId} was told to stop, sent no completion and its status could not be read ${STOP_COMPLETION_MAX_CHECKS} times in a row`
    );
  };

  return {
    instanceId,
    pipelineId,
    completed,
    async stop(): Promise<void> {
      options.beforeStop?.();
      try {
        await runStreamingPipelineStop(pipelineId, () =>
          natives
            ? natives.stop(pipelineId)
            : SherpaOnnx.stopStreamingPipeline(pipelineId)
        );
      } catch (error) {
        // A failed stop leaves no completion to wait for: release the listeners and the
        // segmentation engine now.
        await runCleanup('reject');
        throw error;
      }
      // The stop worked: the completion (reason 'stopped') drives the cleanup, so the events
      // of the tail of the pipeline (an iOS stop resolves before them) still reach the
      // listeners and the engine is detached after them. A rejected completion has already
      // cleaned up. A completion that never comes is caught by the status checks.
      await awaitCompletionAfterStop();
    },
    async flush(): Promise<void> {
      if (natives) {
        await natives.flush(pipelineId);
        return;
      }
      await runStreamingPipelineFlush(pipelineId, () =>
        SherpaOnnx.flushStreamingPipeline(pipelineId)
      );
    },
    async reset(): Promise<void> {
      if (natives) {
        await natives.reset(pipelineId);
        return;
      }
      await runStreamingPipelineControl(pipelineId, () =>
        SherpaOnnx.resetStreamingPipeline(pipelineId)
      );
    },
    async getStatus(): Promise<TStatus> {
      if (natives) return natives.getStatus(pipelineId);
      return SherpaOnnx.getStreamingPipelineStatus(
        pipelineId
      ) as unknown as Promise<TStatus>;
    },
  };
}
