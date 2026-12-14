import { PipelineErrorCode } from '../errors/commonErrorCodes';
import { isProviderFailedCode, sdkError, type SdkError } from '../sdkError';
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
 * The error a failed pipeline reports: `code` is the module code, `completion`
 * the terminal state. A run that failed under a provider other than cpu has
 * `<MODULE>_PROVIDER_FAILED` and `userInfo.provider` (the completion's `errorProvider`); out of
 * memory keeps its `<MODULE>_OUT_OF_MEMORY` code on every provider; an output that went away has
 * the module's `<MODULE>_BUFFER_NOT_FOUND` and the buffer in `userInfo`.
 */
export function pipelineFailureError(completion: StreamingPipelineCompletion) {
  const message =
    completion.error ??
    `Streaming pipeline ${completion.pipelineId} failed with unknown error`;
  const code = completion.errorCode ?? undefined;
  // A provider failure is decided by the native code and named by the native `errorProvider`
  // field; nothing is read out of the message text.
  const provider = isProviderFailedCode(code)
    ? { code, provider: completion.errorProvider ?? 'unknown' }
    : undefined;
  const buffer = completion.errorBuffer ?? undefined;
  return sdkError(
    // The module code of the failure; PIPELINE_FAILED only when native sent none.
    provider?.code ?? code ?? PipelineErrorCode.FAILED,
    message,
    {
      assign: { completion },
      userInfo: provider
        ? { provider: provider.provider, phase: 'run' as const }
        : buffer
        ? ({
            // An output that went away: the buffer, like a start rejection's userInfo.
            bufferId: buffer.bufferId,
            bufferRole: buffer.bufferRole,
            bufferKind: buffer.bufferKind,
          } as NonNullable<SdkError['userInfo']>)
        : undefined,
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

function rejectFinishedPipeline(
  pipelineId: string,
  finished: StreamingPipelineCompletion
): never {
  if (finished.reason === 'error') throw pipelineFailureError(finished);
  throw sdkError(
    PipelineErrorCode.NOT_RUNNING,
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
  try {
    return await call();
  } catch (e) {
    throw remapNativeControlFailure(pipelineId, e);
  }
}

/**
 * A control call that raced the completion: native answers with the failure of the finished
 * pipeline (`code`, `userInfo`). When JS has seen the completion by then, the rejection is the
 * same Error as the one of `completed` (with `completion`); otherwise native's own error stands
 * (same `code` and `userInfo`, no `completion`).
 */
function remapNativeControlFailure(pipelineId: string, e: unknown): unknown {
  const finished = finishedPipelines.get(pipelineId);
  if (finished?.reason === 'error') return pipelineFailureError(finished);
  return e;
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
  try {
    await call();
  } catch (e) {
    throw remapNativeControlFailure(pipelineId, e);
  }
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
