/** Token metadata of one audio part; timestamps are in whole-input seconds. */
export interface PartTokenInfo {
  tokens?: string[];
  timestamps?: number[];
  durations?: number[];
}

/**
 * Joins the token metadata of all parts in order. Timestamps (and durations) are
 * returned only when every part that has tokens also has them, so each array has
 * exactly one entry per joined token.
 */
export function joinSegmentTokenInfo(parts: ReadonlyArray<PartTokenInfo>): {
  tokens: string[];
  timestamps: number[];
  durations: number[];
} {
  const tokens: string[] = [];
  const timestamps: number[] = [];
  const durations: number[] = [];
  let allTimestamps = true;
  let allDurations = true;
  for (const part of parts) {
    const partTokens = part.tokens ?? [];
    if (partTokens.length === 0) continue;
    tokens.push(...partTokens);
    if (part.timestamps?.length === partTokens.length) {
      timestamps.push(...part.timestamps);
    } else {
      allTimestamps = false;
    }
    if (part.durations?.length === partTokens.length) {
      durations.push(...part.durations);
    } else {
      allDurations = false;
    }
  }
  return {
    tokens,
    timestamps: allTimestamps ? timestamps : [],
    durations: allDurations ? durations : [],
  };
}
