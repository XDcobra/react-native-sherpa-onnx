import SherpaOnnx from '../NativeSherpaOnnx';
import { SpeakerEmbeddingErrorCode } from './customConfig';
import {
  sdkAbortError,
  withNativeOperation,
} from '../pipeline/operationProgress';

/** The error a `signal` cancel rejects with: `name: 'AbortError'`, like the other offline engines. */
export function speakerEmbeddingAbortError(): Error {
  return sdkAbortError(SpeakerEmbeddingErrorCode.CANCELLED);
}

/**
 * Runs one native embedding call under `signal`. `call` receives the
 * operation id to pass to native code. A native cancel rejection becomes the
 * `AbortError` (see {@link withNativeOperation}).
 */
export function runWithSpeakerEmbeddingCancel<T>(
  instanceId: string,
  signal: AbortSignal,
  call: (operationId: string) => Promise<T>
): Promise<T> {
  return withNativeOperation<never, T>({
    prefix: instanceId,
    signal,
    cancelledCode: SpeakerEmbeddingErrorCode.CANCELLED,
    cancel: (operationId) => SherpaOnnx.cancelSpeakerEmbedding(operationId),
    run: call,
  });
}
