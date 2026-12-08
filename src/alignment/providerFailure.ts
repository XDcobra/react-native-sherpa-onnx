/**
 * Execution-provider failures of the native alignment calls (`alignAccurateFromPcm`,
 * `alignAccurateForcedCtcFromPcm`).
 * @internal
 */
/**
 * `userInfo` of a native `ALIGNMENT_PROVIDER_FAILED` rejection of a call: the provider the native
 * side sent, else the one named at the end of the message. A call only fails in phase `run`; the
 * model's own init failure rejects `createAlignment`.
 */
export function providerUserInfoOf(
  error: unknown,
  message: string
): {
  provider: string;
  phase: 'run';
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
  return { provider, phase: 'run' };
}

/** The message without a leading `<code>: `. */
export function withoutCodePrefix(message: string, code: string): string {
  return message.startsWith(`${code}:`)
    ? message.slice(code.length + 1).trim()
    : message;
}
