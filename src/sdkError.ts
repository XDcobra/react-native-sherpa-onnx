/**
 * An SDK error raised in JavaScript, shaped like the native rejections: an
 * `Error` whose `code` is the error code (`VIDEO_INVALID_ARGUMENT`, …). The
 * message starts with the code, as `CODE: detail`.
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
  const err = new Error(`${code}: ${message}`) as SdkError;
  err.code = code;
  return err;
}
