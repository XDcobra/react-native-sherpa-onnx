import SherpaOnnx from '../NativeSherpaOnnx';
import { SpeakerEmbeddingErrorCode } from './customConfig';
import { sdkError } from '../sdkError';

let speakerEmbeddingOperationCounter = 0;
/**
 * Distinguishes this JS session's operation ids from those of an earlier one:
 * the counter restarts after a reload, and native code keeps a cancel for an
 * id whose operation never started, which must not hit a later operation that
 * reuses the id.
 */
const speakerEmbeddingSession = `${Date.now().toString(36)}${Math.random()
  .toString(36)
  .slice(2, 6)}`;

/** The error a `signal` cancel rejects with: `name: 'AbortError'`, like the other offline engines. */
export function speakerEmbeddingAbortError(): Error {
  return Object.assign(
    sdkError(SpeakerEmbeddingErrorCode.CANCELLED, `operation cancelled`),
    { name: 'AbortError', code: SpeakerEmbeddingErrorCode.CANCELLED }
  );
}

function isNativeCancel(err: unknown): boolean {
  return (
    (err as { code?: unknown } | null)?.code ===
    SpeakerEmbeddingErrorCode.CANCELLED
  );
}

/**
 * Runs one native embedding call under `signal`. `call` receives the
 * operation id to pass to native code. The native call is issued before the
 * abort listener is attached, so a cancel always follows the call it belongs
 * to; a native cancel rejection becomes the `AbortError`.
 */
export async function runWithSpeakerEmbeddingCancel<T>(
  instanceId: string,
  signal: AbortSignal,
  call: (operationId: string) => Promise<T>
): Promise<T> {
  if (signal.aborted) throw speakerEmbeddingAbortError();
  const operationId = `${instanceId}_${speakerEmbeddingSession}_op${++speakerEmbeddingOperationCounter}`;
  const pending = call(operationId);
  const onAbort = () => {
    SherpaOnnx.cancelSpeakerEmbedding(operationId).catch(() => {});
  };
  signal.addEventListener('abort', onAbort);
  try {
    return await pending;
  } catch (err) {
    if (isNativeCancel(err)) throw speakerEmbeddingAbortError();
    throw err;
  } finally {
    signal.removeEventListener('abort', onAbort);
  }
}
