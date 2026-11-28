import type { AudioTimeRange } from './types';
import { AudioSaveErrorCode } from './types';
import { sdkError } from '../sdkError';

/**
 * Validate and merge overlapping/touching ranges.
 * Returns `undefined` when omitted/empty (encode full input).
 * @throws {Error} `AUDIO_SAVE_INVALID_RANGE` — NaN or inverted range.
 */
export function normalizeAudioTimeRanges(
  ranges?: ReadonlyArray<AudioTimeRange> | null
): AudioTimeRange[] | undefined {
  if (ranges == null || ranges.length === 0) {
    return undefined;
  }

  const sorted: AudioTimeRange[] = [];
  for (const raw of ranges) {
    const fromUs = Number(raw?.fromUs);
    const toUs = Number(raw?.toUs);
    if (!Number.isFinite(fromUs) || !Number.isFinite(toUs) || toUs <= fromUs) {
      throw Object.assign(
        sdkError(
          AudioSaveErrorCode.INVALID_RANGE,
          `each range requires finite fromUs < toUs (exclusive end)`
        ),
        { code: AudioSaveErrorCode.INVALID_RANGE }
      );
    }
    sorted.push({ fromUs, toUs });
  }

  sorted.sort((a, b) => a.fromUs - b.fromUs || a.toUs - b.toUs);

  const merged: AudioTimeRange[] = [];
  for (const r of sorted) {
    const last = merged[merged.length - 1];
    if (!last || r.fromUs > last.toUs) {
      merged.push({ fromUs: r.fromUs, toUs: r.toUs });
    } else if (r.toUs > last.toUs) {
      last.toUs = r.toUs;
    }
  }
  return merged;
}
