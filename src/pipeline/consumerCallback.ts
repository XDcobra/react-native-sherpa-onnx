import { sdkError } from '../sdkError';
import { OrchestrationErrorCode } from './cancellation';

/**
 * The callbacks of an offline run that deliberately fail the run when they throw (data
 * consumers: the caller builds its result from what they receive). Every other callback is a
 * notification: `onProgress` through `reportProgress`, listeners through `dispatchSafely`; a
 * throw is ignored. See docs/engine-lifecycle.md ("Callbacks").
 */
export const DATA_CONSUMER_CALLBACKS = [
  'onSegment',
  'onLabeled',
  'onVerified',
  'onDocument',
] as const;

export type DataConsumerCallbackName = (typeof DATA_CONSUMER_CALLBACKS)[number];

/**
 * Calls a data-consumer callback. Whatever it throws fails the run with
 * `ORCHESTRATION_CONSUMER_FAILED`: the message names the callback and keeps the original
 * message, the original error is `cause`.
 */
export function callDataConsumer<A extends unknown[]>(
  name: DataConsumerCallbackName,
  callback: ((...args: A) => void) | undefined,
  ...args: A
): void {
  if (!callback) return;
  try {
    callback(...args);
  } catch (error) {
    throw sdkError(
      OrchestrationErrorCode.CONSUMER_FAILED,
      `${name} threw: ${
        error instanceof Error ? error.message : String(error)
      }`,
      { cause: error }
    );
  }
}
