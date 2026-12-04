/**
 * An SDK error raised in JavaScript, shaped like the native rejections: an
 * `Error` whose `code` is the error code (`VIDEO_INVALID_ARGUMENT`, …). The
 * message starts with the code, as `CODE: detail` (the prefix is not added twice when `message` already starts with it).
 */
export type SdkError = Error & {
  code: string;
  /**
   * Native details. `<MODULE>_PROVIDER_FAILED` rejections carry the execution
   * provider the run failed under in `userInfo.provider`.
   */
  userInfo?: { provider?: string } & Record<string, unknown>;
};

/** @internal builds an {@link SdkError}. */
export function sdkError(code: string, message: string): SdkError {
  const prefix = `${code}:`;
  const text = message.startsWith(prefix) ? message : `${prefix} ${message}`;
  const err = new Error(text) as SdkError;
  err.code = code;
  return err;
}

/**
 * @internal an {@link SdkError} for a failed run: a `<MODULE>_PROVIDER_FAILED`
 * code carries the engine's execution provider in `userInfo.provider`, like the
 * native rejections.
 */
export function sdkRunError(
  code: string,
  message: string,
  executionProvider: string
): SdkError {
  const err = sdkError(code, message);
  if (code.endsWith('_PROVIDER_FAILED')) {
    err.userInfo = { provider: executionProvider };
  }
  return err;
}
