import { sdkError, type SdkError } from '../sdkError';

/** Which codes belong to a module: a prefix (`PDF_`) or the set of the catalog values. */
export type ModuleCodeMatcher =
  | { prefix: string }
  | { codes: ReadonlySet<string> };

/** @internal the `error.code` of a native rejection when it is a non-empty string. */
export function nativeErrorCode(err: unknown): string | undefined {
  if (typeof err !== 'object' || err === null) return undefined;
  const code = (err as { code?: unknown }).code;
  return typeof code === 'string' && code.trim().length > 0
    ? code.trim()
    : undefined;
}

/** @internal `code` when it belongs to the module (prefix or catalog set), else `undefined`. */
export function moduleCodeOf(
  code: string | undefined,
  module: ModuleCodeMatcher
): string | undefined {
  if (!code) return undefined;
  if ('prefix' in module) {
    return code.startsWith(module.prefix) ? code : undefined;
  }
  return module.codes.has(code) ? code : undefined;
}

/** @internal the text of a rejected value. */
export function nativeErrorMessage(err: unknown): string {
  if (err instanceof Error) return err.message;
  if (typeof err === 'object' && err !== null) {
    const message = (err as { message?: unknown }).message;
    if (typeof message === 'string') return message;
  }
  return String(err);
}

export type NativeErrorMatchOptions = {
  /** Catalog values of the module. */
  knownCodes?: ReadonlySet<string>;
  /** Module prefix, for example `PDF_`. */
  prefix?: string;
  /**
   * Also accept a known code that only appears inside the message (a rejection whose
   * `error.code` is missing); needs `knownCodes`.
   */
  matchMessage?: boolean;
};

/**
 * @internal the module code of a native rejection: `error.code` when it belongs to the module,
 * with `matchMessage` also the first known code named in the message; `undefined` otherwise.
 */
export function matchNativeCode(
  err: unknown,
  options: NativeErrorMatchOptions
): string | undefined {
  const module: ModuleCodeMatcher[] = [];
  if (options.knownCodes) module.push({ codes: options.knownCodes });
  if (options.prefix) module.push({ prefix: options.prefix });
  const code = nativeErrorCode(err);
  for (const m of module) {
    const hit = moduleCodeOf(code, m);
    if (hit) return hit;
  }
  if (options.matchMessage && options.knownCodes) {
    const message = nativeErrorMessage(err);
    for (const known of options.knownCodes) {
      if (message.includes(known)) return known;
    }
  }
  return undefined;
}

export type MapNativeErrorOptions = NativeErrorMatchOptions & {
  /** Code used when the rejection carries no module code. */
  fallbackCode: string;
  /** Rewrites the native message of the chosen code (feature-specific wording). */
  rewriteMessage?: (code: string, message: string) => string;
};

/**
 * @internal normalizes a native rejection into an {@link SdkError}. The code is `err.code` when
 * it belongs to the module (`knownCodes` / `prefix`), else `fallbackCode`. The native error is
 * kept as `cause`; a native `userInfo` object is copied.
 */
export function mapNativeError(
  err: unknown,
  options: MapNativeErrorOptions
): SdkError {
  const code = matchNativeCode(err, options) ?? options.fallbackCode;
  let message = nativeErrorMessage(err);
  if (options.rewriteMessage) message = options.rewriteMessage(code, message);
  const info =
    typeof err === 'object' && err !== null
      ? (err as { userInfo?: unknown }).userInfo
      : undefined;
  return sdkError(code, message, {
    cause: err,
    userInfo:
      typeof info === 'object' && info !== null
        ? (info as SdkError['userInfo'])
        : undefined,
  });
}
