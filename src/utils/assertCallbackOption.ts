import { sdkError } from '../sdkError';

/**
 * Throws `sdkError(code, '<name> must be a function')` when an optional callback option is set
 * (not null / undefined) but is not a function.
 */
export function assertCallbackOption(
  value: unknown,
  code: string,
  name: string
): void {
  if (value != null && typeof value !== 'function') {
    throw sdkError(code, `${name} must be a function`);
  }
}
