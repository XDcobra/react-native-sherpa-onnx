/**
 * Dev-only notice that a user callback threw. The error is still swallowed (a listener never
 * fails the operation it observes); in release builds nothing is logged.
 */
export function warnCallbackThrew(what: string, error: unknown): void {
  if (typeof __DEV__ !== 'undefined' && __DEV__) {
    console.warn(`[sherpa-onnx] ${what} threw and was ignored:`, error);
  }
}

/**
 * Calls a listener with an event and swallows whatever it throws, so one faulty listener cannot
 * break the others or the native event pump. Returns whether the listener returned normally.
 * In development builds the throw is reported once through `console.warn`.
 */
export function dispatchSafely<T>(
  listener: (event: T) => void,
  event: T
): boolean {
  try {
    listener(event);
    return true;
  } catch (error) {
    warnCallbackThrew('an event listener', error);
    return false;
  }
}
