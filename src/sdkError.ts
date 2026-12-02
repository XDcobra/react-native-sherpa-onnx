/**
 * An SDK error raised in JavaScript, shaped like the native rejections: an
 * `Error` whose `code` is the error code (`VIDEO_INVALID_ARGUMENT`, …). The
 * message starts with the code, as `CODE: detail` (the prefix is not added twice when `message` already starts with it).
 */
export type SdkError = Error & { code: string };

/** @internal builds an {@link SdkError}. */
export function sdkError(code: string, message: string): SdkError {
  const prefix = `${code}:`;
  const text = message.startsWith(prefix) ? message : `${prefix} ${message}`;
  const err = new Error(text) as SdkError;
  err.code = code;
  return err;
}
