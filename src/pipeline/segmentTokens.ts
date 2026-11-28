/** Token metadata of one audio part; times are µs from the start of the whole input. */
export interface PartTokenInfo {
  tokens?: string[];
  timestampsUs?: number[];
  durationsUs?: number[];
}

/**
 * Joins the token metadata of all parts in order. Timestamps (and durations) are
 * returned only when every part that has tokens also has them, so each array has
 * exactly one entry per joined token.
 */
export function joinSegmentTokenInfo(parts: ReadonlyArray<PartTokenInfo>): {
  tokens: string[];
  timestampsUs: number[];
  durationsUs: number[];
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
    if (part.timestampsUs?.length === partTokens.length) {
      timestamps.push(...part.timestampsUs);
    } else {
      allTimestamps = false;
    }
    if (part.durationsUs?.length === partTokens.length) {
      durations.push(...part.durationsUs);
    } else {
      allDurations = false;
    }
  }
  return {
    tokens,
    timestampsUs: allTimestamps ? timestamps : [],
    durationsUs: allDurations ? durations : [],
  };
}

/** Language, emotion and event the model reported for one audio part. */
export interface PartLabelInfo {
  lang?: string;
  emotion?: string;
  event?: string;
}

/**
 * Picks the lang / emotion / event of the whole result from the parts: for each
 * field the value that covers the most audio time (`durationUs`), the earliest
 * part on a tie. A field no part has is left out.
 */
export function pickDominantLabels(
  parts: ReadonlyArray<PartLabelInfo & { durationUs?: number }>
): PartLabelInfo {
  const out: PartLabelInfo = {};
  for (const key of ['lang', 'emotion', 'event'] as const) {
    const totals = new Map<string, number>();
    for (const part of parts) {
      const value = part[key];
      if (!value) continue;
      totals.set(value, (totals.get(value) ?? 0) + (part.durationUs ?? 0));
    }
    let best: string | undefined;
    let bestTotal = -1;
    for (const [value, total] of totals) {
      if (total > bestTotal) {
        best = value;
        bestTotal = total;
      }
    }
    if (best !== undefined) out[key] = best;
  }
  return out;
}
