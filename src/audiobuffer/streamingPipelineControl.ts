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

/**
 * A worker that failed under an execution provider other than cpu reports
 * `<MODULE>_PROVIDER_FAILED: <detail> (execution provider <p>)`.
 * @internal
 */
export function providerFailure(
  message: string
): { code: string; provider: string } | undefined {
  const m = /^([A-Z][A-Z0-9_]*_PROVIDER_FAILED): /.exec(message);
  if (!m) return undefined;
  const p = /\(execution provider ([^)]+)\)\s*$/.exec(message);
  return { code: m[1]!, provider: p ? p[1]! : 'unknown' };
}

/**
 * The error a failed pipeline reports: `code` is the module code, `completion`
 * the terminal state. A run that failed under a provider other than cpu has
 * `<MODULE>_PROVIDER_FAILED` and `userInfo.provider`; out of memory keeps its
 * `<MODULE>_OUT_OF_MEMORY` code on every provider; an output that went away has
 * the module's `<MODULE>_BUFFER_NOT_FOUND` and the buffer in `userInfo`.
 */
export function pipelineFailureError(completion: StreamingPipelineCompletion) {
  const message =
    completion.error ??
    `Streaming pipeline ${completion.pipelineId} failed with unknown error`;
  const code = completion.errorCode ?? undefined;
  const outOfMemory = code?.endsWith('_OUT_OF_MEMORY') === true;
  const provider = outOfMemory
    ? undefined
    : providerFailure(message) ??
      (code?.endsWith('_PROVIDER_FAILED')
        ? {
            code,
            provider:
              /\(execution provider ([^)]+)\)\s*$/.exec(message)?.[1] ??
              'unknown',
          }
        : undefined);
  const buffer = completion.errorBuffer ?? undefined;
  return Object.assign(new Error(message), {
    // The module code of the failure; PIPELINE_FAILED only when native sent none.
    code: provider?.code ?? code ?? 'PIPELINE_FAILED',
    completion,
    ...(provider
      ? { userInfo: { provider: provider.provider, phase: 'run' as const } }
      : buffer
      ? {
          // An output that went away: the buffer, like a start rejection's userInfo.
          userInfo: {
            bufferId: buffer.bufferId,
            bufferRole: buffer.bufferRole,
            bufferKind: buffer.bufferKind,
          },
        }
      : {}),
  });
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

function rejectFinishedPipeline(
  pipelineId: string,
  finished: StreamingPipelineCompletion
): never {
  if (finished.reason === 'error') throw pipelineFailureError(finished);
  throw sdkError(
    'PIPELINE_NOT_RUNNING',
    `Streaming pipeline ${pipelineId} already ${
      finished.reason === 'stopped' ? 'stopped' : 'completed'
    }.`
  );
}

/**
 * Runs a `reset` call of a pipeline handle. When the pipeline already finished the call is not
 * sent: a failed pipeline rejects with its own failure (`code` = module code, e.g.
 * `PUNCTUATION_OUT_OF_MEMORY`), a pipeline that ended without error rejects with
 * `PIPELINE_NOT_RUNNING`.
 * @internal
 */
export async function runStreamingPipelineControl<T>(
  pipelineId: string,
  call: () => Promise<T>
): Promise<T> {
  const finished = finishedPipelines.get(pipelineId);
  if (finished) rejectFinishedPipeline(pipelineId, finished);
  return call();
}

/**
 * Runs a `flush` call of a pipeline handle. A pipeline that already finished has nothing left to
 * flush, so the call resolves without being sent (the documented flush, stop, await completed
 * flow works when the pipeline drained on its own first); a pipeline that failed rejects with its
 * own failure.
 * @internal
 */
export async function runStreamingPipelineFlush(
  pipelineId: string,
  call: () => Promise<void>
): Promise<void> {
  const finished = finishedPipelines.get(pipelineId);
  if (finished) {
    if (finished.reason === 'error') throw pipelineFailureError(finished);
    return;
  }
  await call();
}

/**
 * Runs the `stop` call of a pipeline handle. Once JS has seen the pipeline finish there is
 * nothing left to stop, so the call is not sent (defence in depth: native also answers a stop
 * on a finished pipeline).
 * @internal
 */
export async function runStreamingPipelineStop(
  pipelineId: string,
  call: () => Promise<void>
): Promise<void> {
  if (finishedPipelines.has(pipelineId)) return;
  await call();
}

/** @internal test helper */
export function resetFinishedStreamingPipelinesForTests(): void {
  finishedPipelines.clear();
}
