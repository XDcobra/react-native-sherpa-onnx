/**
 * An SDK error raised in JavaScript, shaped like the native rejections: an
 * `Error` whose `code` is the error code (`VIDEO_INVALID_ARGUMENT`, …). The
 * message starts with the code, as `CODE: detail` (the prefix is not added twice when `message` already starts with it).
 */
export type SdkError = Error & {
  code: string;
  /**
   * Native details of an init failure or a provider failure:
   * - every rejection of a create call (`<MODULE>_INIT_FAILED`, `<MODULE>_PROVIDER_FAILED`
   *   with `phase: 'init'`, `<MODULE>_OUT_OF_MEMORY` at create) carries `attempts`, an array
   *   of what was tried (empty when the call failed before the first attempt).
   * - `<MODULE>_PROVIDER_FAILED` (`phase: 'init'`): every attempt of the create call failed
   *   and the last one was not cpu. `provider` is that last attempt, `attempts` lists all.
   * - `<MODULE>_PROVIDER_FAILED` (`phase: 'run'`): a run failed under the execution
   *   provider in `provider`.
   */
  userInfo?: {
    provider?: string;
    phase?: 'init' | 'run';
    attempts?: readonly import('./provider').ProviderAttempt[];
    /** Id of the buffer that failed a pipeline start. */
    bufferId?: string;
    /** Role of the failing buffer: `'input'`, `'output'` or `'auxiliary'`. */
    bufferRole?: 'input' | 'output' | 'auxiliary';
    /** Kind of the failing buffer (`liveAudio`, `offlineAudio`, `liveText`, `offlineText`, `liveSegment` or `offlineSegment`). */
    bufferKind?:
      | 'liveAudio'
      | 'offlineAudio'
      | 'liveText'
      | 'offlineText'
      | 'liveSegment'
      | 'offlineSegment';
  } & Record<string, unknown>;
};

/** Optional parts of an {@link SdkError}. */
export type SdkErrorExtras = {
  /** The error this one wraps (`error.cause`). */
  cause?: unknown;
  /** Native details, see {@link SdkError.userInfo}. */
  userInfo?: SdkError['userInfo'];
  /** Extra fields copied onto the error (for example a pipeline `completion`); `code` and `message` are ignored. */
  assign?: Record<string, unknown>;
};

/**
 * @internal the one builder of a coded JS error: `sdkError(code, message, extras?)`.
 * The message is `CODE: detail`; the code is not added twice when `message` already starts with it.
 */
export function sdkError(
  code: string,
  message: string,
  extras?: SdkErrorExtras
): SdkError {
  const prefix = `${code}:`;
  const text = message.startsWith(prefix) ? message : `${prefix} ${message}`;
  const err = new Error(text) as SdkError;
  err.code = code;
  if (extras) {
    if (extras.cause !== undefined) {
      (err as Error & { cause?: unknown }).cause = extras.cause;
    }
    // A converted native error keeps its details: userInfo falls back to the cause's.
    const causeInfo = (
      extras.cause as { userInfo?: unknown } | null | undefined
    )?.userInfo;
    const userInfo =
      extras.userInfo ??
      (typeof causeInfo === 'object' && causeInfo !== null
        ? (causeInfo as SdkError['userInfo'])
        : undefined);
    if (userInfo !== undefined) err.userInfo = userInfo;
    if (extras.assign) {
      // The code and the message are the contract of the error: extras never replace them.
      for (const [key, value] of Object.entries(extras.assign)) {
        if (key !== 'code' && key !== 'message') {
          (err as unknown as Record<string, unknown>)[key] = value;
        }
      }
    }
  }
  return err;
}

/**
 * @internal true for a `<MODULE>_PROVIDER_FAILED` code: the suffix with a module prefix (a bare
 * `_PROVIDER_FAILED` is not a code), the same check as the native layers.
 */
export function isProviderFailedCode(code: string | null | undefined): boolean {
  const suffix = '_PROVIDER_FAILED';
  return (
    typeof code === 'string' &&
    code.length > suffix.length &&
    code.endsWith(suffix)
  );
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
  if (isProviderFailedCode(code)) {
    err.userInfo = { provider: executionProvider, phase: 'run' };
  }
  return err;
}
