/**
 * Execution-provider fields of the chunked native alignment calls
 * (`alignAccurateFromPcm`, `alignAccurateForcedCtcFromPcm`).
 * @internal
 */

/** `userInfo` of a native `ALIGNMENT_PROVIDER_FAILED` rejection. */
export function providerUserInfoOf(
  error: unknown,
  message: string
): { provider: string } {
  const info =
    typeof error === 'object' && error != null
      ? (error as { userInfo?: { provider?: unknown } }).userInfo
      : undefined;
  if (typeof info?.provider === 'string' && info.provider.length > 0) {
    return { provider: info.provider };
  }
  const m = /\(execution provider ([^)]+)\)\s*$/.exec(message);
  return { provider: m ? m[1]! : 'unknown' };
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

/** The message without a leading `<code>: `. */
export function withoutCodePrefix(message: string, code: string): string {
  return message.startsWith(`${code}:`)
    ? message.slice(code.length + 1).trim()
    : message;
}
