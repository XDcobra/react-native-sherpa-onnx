/**
 * Calls a listener with an event and swallows whatever it throws, so one faulty listener cannot
 * break the others or the native event pump. Returns whether the listener returned normally.
 */
export function dispatchSafely<T>(
  listener: (event: T) => void,
  event: T
): boolean {
  try {
    listener(event);
    return true;
  } catch {
    return false;
  }
}
