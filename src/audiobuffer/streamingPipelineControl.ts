import { sdkError } from '../sdkError';
import type { StreamingPipelineCompletion } from './streamingPipelineTypes';

/** Terminal state of the last pipelines, so a call on a finished handle can report why it ended. */
const FINISHED_PIPELINES_LIMIT = 256;
const finishedPipelines = new Map<string, StreamingPipelineCompletion>();

export function rememberFinishedPipeline(
  completion: StreamingPipelineCompletion
) {
  finishedPipelines.delete(completion.pipelineId);
  finishedPipelines.set(completion.pipelineId, completion);
  if (finishedPipelines.size > FINISHED_PIPELINES_LIMIT) {
    const oldest = finishedPipelines.keys().next().value;
    if (oldest !== undefined) finishedPipelines.delete(oldest);
  }
}

/** The error a failed pipeline reports: `code` is the module code, `completion` the terminal state. */
export function pipelineFailureError(completion: StreamingPipelineCompletion) {
  return Object.assign(
    new Error(
      completion.error ??
        `Streaming pipeline ${completion.pipelineId} failed with unknown error`
    ),
    {
      // The module code of the failure; PIPELINE_FAILED only when native sent none.
      code: completion.errorCode ?? 'PIPELINE_FAILED',
      completion,
    }
  );
}

/**
 * Marks a pipeline `completed` promise as observed, so a failed pipeline whose
 * handle nobody awaits does not raise an unhandled promise rejection. Callers
 * that await it (or chain on it) still get the rejection.
 * @internal
 */
export function markPipelineCompletionHandled<T>(
  promise: Promise<T>
): Promise<T> {
  promise.catch(() => undefined);
  return promise;
}

/**
 * Runs a control call (`flush`, `reset`) of a pipeline handle. When the
 * pipeline already finished the call is not sent: a failed pipeline rejects
 * with its own failure (`code` = module code, e.g. `PUNCTUATION_OUT_OF_MEMORY`),
 * a pipeline that ended without error rejects with `PIPELINE_NOT_RUNNING`.
 * @internal
 */
export async function runStreamingPipelineControl<T>(
  pipelineId: string,
  call: () => Promise<T>
): Promise<T> {
  const finished = finishedPipelines.get(pipelineId);
  if (finished) {
    if (finished.reason === 'error') throw pipelineFailureError(finished);
    throw sdkError(
      'PIPELINE_NOT_RUNNING',
      `Streaming pipeline ${pipelineId} already ${
        finished.reason === 'stopped' ? 'stopped' : 'completed'
      }.`
    );
  }
  return call();
}

/** @internal test helper */
export function resetFinishedStreamingPipelinesForTests(): void {
  finishedPipelines.clear();
}
