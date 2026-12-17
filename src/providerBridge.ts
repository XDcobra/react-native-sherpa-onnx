import type {
  ExecutionProvider,
  ProviderAttempt,
  ProviderAttemptOutcome,
  ProviderAttemptReason,
  ProviderRequest,
} from './provider';
import { ProviderErrorCode } from './errors/commonErrorCodes';
import { isProviderFailedCode, sdkError, type SdkError } from './sdkError';

/**
 * @internal `<name>:file:///a/b.cfg` becomes `<name>:/a/b.cfg` (percent-escapes decoded),
 * so the file APIs' URIs work; any other entry is returned as it is. Native code does
 * the same (`NormalizeProviderEntry`), because the sherpa-onnx engines read the path.
 * A path that decodes to a control character (`%0A`, `%00`) is rejected with
 * `PROVIDER_INVALID_REQUEST`: one entry must stay one attempt and one path.
 */
export function normalizeProviderEntry(entry: string): string {
  const colon = entry.indexOf(':');
  if (colon < 0) return entry;
  const file = entry.slice(colon + 1).trim();
  if (!/^file:\/\//i.test(file)) return entry;
  let path = file.slice('file://'.length).replace(/^localhost(?=\/)/i, '');
  try {
    path = decodeURIComponent(path);
  } catch {
    // keep the text as it is; native code then reports the file as unreadable
  }
  // eslint-disable-next-line no-control-regex
  if (/[\u0000-\u001f\u007f]/.test(path)) {
    throw sdkError(
      ProviderErrorCode.INVALID_REQUEST,
      'a file URI must not decode to a control character.'
    );
  }
  return `${entry.slice(0, colon + 1)}${path}`;
}

/**
 * @internal the native form of a `provider` option: the entries joined by a newline
 * (a string is one entry). `undefined` is the default, `'cpu'`. Rejects an invalid request
 * with `PROVIDER_INVALID_REQUEST`; it never adds an entry.
 */
export function encodeProviderRequest(
  provider: ProviderRequest | undefined
): string {
  if (provider === undefined) return 'cpu';
  let entries: readonly unknown[];
  if (typeof provider === 'string') {
    entries = [provider];
  } else if (Array.isArray(provider)) {
    entries = provider;
  } else {
    throw sdkError(
      ProviderErrorCode.INVALID_REQUEST,
      'provider must be a string or a list of strings.'
    );
  }
  if (entries.length === 0) {
    throw sdkError(
      ProviderErrorCode.INVALID_REQUEST,
      "provider must not be an empty list; pass ['cpu'] for cpu."
    );
  }
  const out: string[] = [];
  for (const entry of entries) {
    const text = typeof entry === 'string' ? entry.trim() : '';
    if (text.length === 0 || /[\r\n]/.test(text)) {
      throw sdkError(
        ProviderErrorCode.INVALID_REQUEST,
        'every provider entry must be a non-empty single-line string.'
      );
    }
    out.push(normalizeProviderEntry(text));
  }
  return out.join('\n');
}

/** @internal `executionProvider` of a native init result; `'cpu'` when absent. */
export function executionProviderOf(
  raw: { executionProvider?: string | null } | null | undefined
): ExecutionProvider {
  const p = raw?.executionProvider;
  return typeof p === 'string' && p.length > 0 ? p : 'cpu';
}

/** @internal `providerAttempts` of a native init result (empty when absent). */
export function providerAttemptsOf(
  raw: object | null | undefined
): readonly ProviderAttempt[] {
  const list = (raw as { providerAttempts?: unknown } | null | undefined)
    ?.providerAttempts;
  if (!Array.isArray(list)) return [];
  const out: ProviderAttempt[] = [];
  for (const item of list) {
    if (item == null || typeof item !== 'object') continue;
    const a = item as Record<string, unknown>;
    if (typeof a.provider !== 'string' || typeof a.outcome !== 'string') {
      continue;
    }
    const attempt: ProviderAttempt = {
      provider: a.provider,
      outcome: a.outcome as ProviderAttemptOutcome,
      durationMs: typeof a.durationMs === 'number' ? a.durationMs : 0,
    };
    if (typeof a.model === 'string' && a.model.length > 0) {
      attempt.model = a.model;
    }
    if (typeof a.reason === 'string' && a.reason.length > 0) {
      attempt.reason = a.reason as ProviderAttemptReason;
    }
    if (typeof a.message === 'string' && a.message.length > 0) {
      attempt.message = a.message;
    }
    out.push(attempt);
  }
  return out;
}

/**
 * @internal an {@link SdkError} for an init that failed in JavaScript or in a native result
 * (`success: false`): `userInfo.attempts` is always an array (the attempts of `raw`, empty
 * when the call failed before the first one), and a `<MODULE>_PROVIDER_FAILED` carries
 * `provider` (the last attempt) and `phase: 'init'`, like the native rejections.
 */
export function sdkInitError(
  code: string,
  message: string,
  raw?: object | null
): SdkError {
  const err = sdkError(code, message);
  const attempts = providerAttemptsOf(raw);
  err.userInfo = { attempts };
  if (isProviderFailedCode(code)) {
    err.userInfo.provider =
      attempts[attempts.length - 1]?.provider ?? 'unknown';
    err.userInfo.phase = 'init';
  }
  return err;
}
