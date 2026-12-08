/**
 * Execution-provider fields of the chunked native alignment calls
 * (`alignAccurateFromPcm`, `alignAccurateForcedCtcFromPcm`).
 * @internal
 */
import { providerAttemptsOf, type ProviderAttempt } from '../provider';

/**
 * `userInfo` of a native `ALIGNMENT_PROVIDER_FAILED` rejection: the provider, the phase
 * (`init`: the session's own attempts failed, with `attempts`; `run`) as the native side sent them.
 */
export function providerUserInfoOf(
  error: unknown,
  message: string
): {
  provider: string;
  phase: 'init' | 'run';
  attempts?: readonly ProviderAttempt[];
} {
  const info =
    typeof error === 'object' && error != null
      ? (error as { userInfo?: Record<string, unknown> }).userInfo
      : undefined;
  const m = /\(execution provider ([^)]+)\)\s*$/.exec(message);
  const provider =
    typeof info?.provider === 'string' && info.provider.length > 0
      ? info.provider
      : m
      ? m[1]!
      : 'unknown';
  if (info?.phase === 'init') {
    return {
      provider,
      phase: 'init',
      attempts: providerAttemptsOf({ providerAttempts: info.attempts }),
    };
  }
  return { provider, phase: 'run' };
}

/** `executionProvider` of one native result, when it names one. */
export function executionProviderOfNativeResult(
  raw: unknown
): string | undefined {
  const p =
    typeof raw === 'object' && raw != null
      ? (raw as { executionProvider?: unknown }).executionProvider
      : undefined;
  return typeof p === 'string' && p.length > 0 ? p : undefined;
}

/** True when one native result reports that its call created the alignment session. */
export function sessionCreatedOfNativeResult(raw: unknown): boolean {
  return (
    typeof raw === 'object' &&
    raw != null &&
    (raw as { sessionCreated?: unknown }).sessionCreated === true
  );
}

/** `providerAttempts` of one native result, when it has some. */
export function providerAttemptsOfNativeResult(
  raw: unknown
): readonly ProviderAttempt[] | undefined {
  const attempts = providerAttemptsOf(
    typeof raw === 'object' && raw != null
      ? (raw as { providerAttempts?: unknown })
      : undefined
  );
  return attempts.length > 0 ? attempts : undefined;
}

/** The message without a leading `<code>: `. */
export function withoutCodePrefix(message: string, code: string): string {
  return message.startsWith(`${code}:`)
    ? message.slice(code.length + 1).trim()
    : message;
}
