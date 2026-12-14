import SherpaOnnx from '../NativeSherpaOnnx';
import { createStreamingPipelineCompletionPromise } from '../audiobuffer/streamingPipelineCompletion';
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
import { sdkError } from '../sdkError';

/** Why the shared cleanup runs: the completion reason, or `'reject'` (a failed `stop()`, a rejected `completed`). */
export type LivePipelineCleanupReason =
  | StreamingPipelineCompletionReason
  | 'reject';

/**
 * The default `flushFinal` of the segmentation detach: the pipeline ended without an error
 * (completed, output finalized, stopped), so the last open segment is committed. After a failure
 * (`'error'`, a rejected `completed`, a failed `stop()`) the pipeline cannot use that last
 * segment, so it is dropped.
 */
export function defaultFlushFinalFor(
  reason: LivePipelineCleanupReason
): boolean {
  return reason !== 'error' && reason !== 'reject';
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
  /** How `completed` ended, for the detach. Default: `completion.reason` (`'completed'` when it has none). */
  reasonOf?: (completion: TCompletion) => StreamingPipelineCompletionReason;
  /** Native stop. Default: `SherpaOnnx.stopStreamingPipeline`. */
  stopNative?: (pipelineId: string) => Promise<void>;
  /** Native flush / reset / status of a module whose pipelines do not use the shared natives. */
  flushNative?: (pipelineId: string) => Promise<void>;
  resetNative?: (pipelineId: string) => Promise<void>;
  getStatusNative?: (pipelineId: string) => Promise<TStatus>;
  /** Runs at the start of `stop()`, before the native stop. */
  beforeStop?: () => void;
  /** Runs at the start of `flush()`. */
  beforeFlush?: () => void;
  /** Unsubscribes (event listeners): each is called once, at the start of the cleanup. */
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
 * The cleanup (listeners removed, `onCleanup`, the attached segmentation engine detached) runs
 * once, on the first terminal path: the pipeline completes, `completed` rejects, `stop()`
 * succeeds or fails, or the engine stops it on destroy. It never leaves an attached engine
 * behind. `completed` is marked as handled, so a failed pipeline whose handle nobody awaits
 * raises no unhandled rejection.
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
  const { instanceId, pipelineId, attachedEngineId } = options;
  const flushFinalFor = options.flushFinalFor ?? defaultFlushFinalFor;
  const stopNative =
    options.stopNative ?? ((id) => SherpaOnnx.stopStreamingPipeline(id));
  const reasonOf =
    options.reasonOf ??
    ((completion: TCompletion): StreamingPipelineCompletionReason =>
      (completion as { reason?: StreamingPipelineCompletionReason } | null)
        ?.reason ?? 'completed');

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

  return {
    instanceId,
    pipelineId,
    completed,
    async stop(): Promise<void> {
      options.beforeStop?.();
      try {
        await runStreamingPipelineStop(pipelineId, () =>
          stopNative(pipelineId)
        );
      } catch (error) {
        // A failed stop still releases the segmentation engine and the listeners.
        await runCleanup('reject');
        throw error;
      }
      await runCleanup('stopped');
    },
    async flush(): Promise<void> {
      options.beforeFlush?.();
      if (options.flushNative) {
        await options.flushNative(pipelineId);
        return;
      }
      await runStreamingPipelineFlush(pipelineId, () =>
        SherpaOnnx.flushStreamingPipeline(pipelineId)
      );
    },
    async reset(): Promise<void> {
      if (options.resetNative) {
        await options.resetNative(pipelineId);
        return;
      }
      await runStreamingPipelineControl(pipelineId, () =>
        SherpaOnnx.resetStreamingPipeline(pipelineId)
      );
    },
    async getStatus(): Promise<TStatus> {
      if (options.getStatusNative) return options.getStatusNative(pipelineId);
      return SherpaOnnx.getStreamingPipelineStatus(
        pipelineId
      ) as unknown as Promise<TStatus>;
    },
  };
}

/**
 * @internal rejects a live start with `code` (`<MODULE>_PIPELINE_ALREADY_RUNNING`) while this
 * engine's last pipeline still runs. One status call, only when the engine has a pipeline id.
 */
export async function assertNoActivePipeline(options: {
  /** The module's `<MODULE>_PIPELINE_ALREADY_RUNNING` catalog code. */
  code: string;
  instanceId: string;
  /** The pipeline the engine started last, `null` when it has none. */
  activePipelineId: string | null;
  /** What the message calls the pipeline, for example `STT`. */
  label: string;
  /** Status of the pipeline. Default: the shared `getStreamingPipelineStatus`. */
  getStatus?: (pipelineId: string) => Promise<{ isRunning: boolean }>;
}): Promise<void> {
  const { activePipelineId } = options;
  if (!activePipelineId) return;
  const status = await (
    options.getStatus ??
    ((id: string) => SherpaOnnx.getStreamingPipelineStatus(id))
  )(activePipelineId);
  if (status.isRunning) {
    throw sdkError(
      options.code,
      `${options.label} pipeline already running for engine ${options.instanceId}`
    );
  }
}
