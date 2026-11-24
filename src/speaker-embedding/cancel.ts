import SherpaOnnx from '../NativeSherpaOnnx';
import { SpeakerEmbeddingErrorCode } from './customConfig';

let speakerEmbeddingOperationCounter = 0;

/** The error a `signal` cancel rejects with: `name: 'AbortError'`, like the other offline engines. */
export function speakerEmbeddingAbortError(): Error {
  return Object.assign(
    new Error(`${SpeakerEmbeddingErrorCode.CANCELLED}: operation cancelled`),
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
  const operationId = `${instanceId}_op${++speakerEmbeddingOperationCounter}`;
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
