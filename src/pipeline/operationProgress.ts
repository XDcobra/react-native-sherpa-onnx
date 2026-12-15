import { NativeEventEmitter, NativeModules } from 'react-native';
import { sdkError } from '../sdkError';
import { nativeErrorCode } from '../nativeBridge/nativeErrors';
import { warnCallbackThrew } from '../utils/dispatchSafely';
import type { SdkError } from '../sdkError';

/**
 * Distinguishes this JS session's operation ids from those of an earlier one: the counter
 * restarts after a reload, and native code keeps a cancel for an id whose operation never
 * started, which must not hit a later operation that reuses the id.
 */
const sessionToken = `${Date.now().toString(36)}${Math.random()
  .toString(36)
  .slice(2, 6)}`;

let operationCounter = 0;

/** A process-unique id for one native operation: `<prefix>_<session>_<n>`. */
export function nextOperationId(prefix: string): string {
  operationCounter += 1;
  return `${prefix}_${sessionToken}_${operationCounter}`;
}

/**
 * The error of an operation stopped through `signal` or cancelled natively: `name` is
 * `'AbortError'`, `code` is the module's cancelled code (`DECODE_CANCELLED`, …).
 */
export function sdkAbortError(
  code: string,
  message: string = 'operation cancelled',
  cause?: unknown
): SdkError {
  return sdkError(code, message, {
    assign: { name: 'AbortError' },
    ...(cause !== undefined ? { cause } : {}),
  });
}

/** True for an error built by {@link sdkAbortError} (or any error named `'AbortError'`). */
export function isAbortError(err: unknown): boolean {
  return (err as { name?: unknown } | null)?.name === 'AbortError';
}

/**
 * The rejection of an operation after a native cancel: an error carrying `cancelledCode` that is
 * not yet an `AbortError` becomes {@link sdkAbortError} (message and `cause` kept); with
 * `isOtherCancel`, a cancellation of another module that ended this operation (an orchestrator
 * cancel, an `AbortError` of a decode) becomes it as well. Any other error is returned as is.
 */
export function shapeNativeCancel(
  err: unknown,
  cancelledCode: string,
  isOtherCancel?: (err: unknown) => boolean
): unknown {
  if (nativeErrorCode(err) === cancelledCode) {
    return isAbortError(err)
      ? err
      : sdkAbortError(
          cancelledCode,
          err instanceof Error ? err.message : undefined,
          err
        );
  }
  if (isOtherCancel?.(err)) {
    return sdkAbortError(cancelledCode, undefined, err);
  }
  return err;
}

/** Runs a native cancel call, ignoring a rejection and a synchronous throw. */
export function cancelNativeOperation(
  cancel: () => Promise<unknown> | void
): void {
  try {
    Promise.resolve(cancel()).catch(() => {});
  } catch {
    /* a cancel never fails the operation */
  }
}

/** Calls `onProgress`; whatever it throws is ignored so a listener cannot fail the operation. */
export function reportProgress<A extends unknown[]>(
  onProgress: ((...args: A) => void) | undefined,
  ...args: A
): void {
  if (!onProgress) return;
  try {
    onProgress(...args);
  } catch (error) {
    // Progress callbacks never fail the operation; a development build says so once per throw.
    warnCallbackThrew('onProgress', error);
  }
}

/**
 * Subscribes `onProgress` to a native progress event of one operation. `mapEvent` maps the raw
 * event to the public progress (null drops it); by default the raw event is passed on when its
 * `operationId` is the operation's. `onProgress` throwing is ignored. Returns the subscription
 * to `remove()`; without `onProgress` nothing is subscribed.
 */
export function subscribeOperationProgress<TProgress>(opts: {
  eventName: string;
  operationId: string;
  onProgress?: (progress: TProgress) => void;
  mapEvent?: (raw: unknown, operationId: string) => TProgress | null;
}): { remove: () => void } | null {
  const { eventName, operationId, onProgress, mapEvent } = opts;
  if (!onProgress) return null;
  const emitter = new NativeEventEmitter(NativeModules.SherpaOnnx as any);
  return emitter.addListener(eventName, (...args: readonly unknown[]) => {
    const raw = args[0];
    let progress: TProgress | null;
    try {
      progress = mapEvent
        ? mapEvent(raw, operationId)
        : (raw as { operationId?: unknown } | null)?.operationId === operationId
        ? (raw as TProgress)
        : null;
    } catch {
      return;
    }
    if (progress != null) reportProgress(onProgress, progress);
  });
}

export type WithNativeOperationOptions<TProgress, TResult> = {
  /** Operation id prefix, see {@link nextOperationId}. */
  prefix: string;
  signal?: AbortSignal;
  /** The module's cancelled code (`DECODE_CANCELLED`, …): the code of the `AbortError`. */
  cancelledCode: string;
  /** Native progress event; with `onProgress`, subscribed before `run` and always removed. */
  eventName?: string;
  mapEvent?: (raw: unknown, operationId: string) => TProgress | null;
  onProgress?: (progress: TProgress) => void;
  /**
   * Native cancel for the operation id; its rejection is ignored. Omit for an operation native
   * code cannot stop: `signal` is then only checked before `run`.
   */
  cancel?: (operationId: string) => Promise<unknown> | void;
  /** The native call. Receives the operation id to pass to native code. */
  run: (operationId: string) => Promise<TResult>;
  /**
   * When `signal` is aborted by the time `run` rejects, reject with the `AbortError` whatever
   * the native error was (for engines whose cancel surfaces as a generic failure).
   */
  abortedSignalWins?: boolean;
};

/**
 * Runs one native operation with the shared progress / cancel wiring:
 * - a fresh {@link nextOperationId};
 * - `onProgress` fed from the native event (a throwing callback is ignored), removed at the end;
 * - `signal` aborts call `cancel` (rejection ignored); a signal already aborted rejects with
 *   {@link sdkAbortError} before `run`;
 * - a native cancel rejection (`cancelledCode`) becomes the same `AbortError`.
 * The native call is issued before the abort listener is attached, so a cancel always follows
 * the call it belongs to. One native call, one event subscription: no extra roundtrip.
 */
export async function withNativeOperation<TProgress, TResult>(
  opts: WithNativeOperationOptions<TProgress, TResult>
): Promise<TResult> {
  const { signal, cancelledCode } = opts;
  if (signal?.aborted) {
    throw sdkAbortError(cancelledCode);
  }
  const operationId = nextOperationId(opts.prefix);
  const subscription =
    opts.eventName !== undefined
      ? subscribeOperationProgress<TProgress>({
          eventName: opts.eventName,
          operationId,
          onProgress: opts.onProgress,
          mapEvent: opts.mapEvent,
        })
      : null;
  let onAbort: (() => void) | null = null;
  try {
    const pending = opts.run(operationId);
    if (signal && opts.cancel) {
      const cancel = opts.cancel;
      onAbort = () => cancelNativeOperation(() => cancel(operationId));
      signal.addEventListener('abort', onAbort);
      if (signal.aborted) onAbort();
    }
    return await pending;
  } catch (err) {
    if (opts.abortedSignalWins && signal?.aborted && !isAbortError(err)) {
      throw sdkAbortError(cancelledCode, undefined, err);
    }
    throw shapeNativeCancel(err, cancelledCode);
  } finally {
    subscription?.remove();
    if (signal && onAbort) signal.removeEventListener('abort', onAbort);
  }
}
