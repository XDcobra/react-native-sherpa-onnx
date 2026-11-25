import { normalizeAudioTimeRanges } from '../ranges';
import { AudioSaveErrorCode } from '../types';

describe('normalizeAudioTimeRanges', () => {
  it('returns undefined for omitted or empty ranges', () => {
    expect(normalizeAudioTimeRanges(undefined)).toBeUndefined();
    expect(normalizeAudioTimeRanges(null)).toBeUndefined();
    expect(normalizeAudioTimeRanges([])).toBeUndefined();
  });

  it('rejects NaN and inverted ranges', () => {
    expect(() =>
      normalizeAudioTimeRanges([{ fromUs: Number.NaN, toUs: 10_000 }])
    ).toThrow(AudioSaveErrorCode.INVALID_RANGE);
    expect(() =>
      normalizeAudioTimeRanges([{ fromUs: 10_000, toUs: 10_000 }])
    ).toThrow(AudioSaveErrorCode.INVALID_RANGE);
    expect(() =>
      normalizeAudioTimeRanges([{ fromUs: 20_000, toUs: 10_000 }])
    ).toThrow(AudioSaveErrorCode.INVALID_RANGE);
  });

  it('sorts and merges overlapping and touching ranges', () => {
    expect(
      normalizeAudioTimeRanges([
        { fromUs: 100_000, toUs: 200_000 },
        { fromUs: 50_000, toUs: 80_000 },
        { fromUs: 180_000, toUs: 250_000 },
        { fromUs: 250_000, toUs: 300_000 },
      ])
    ).toEqual([
      { fromUs: 50_000, toUs: 80_000 },
      { fromUs: 100_000, toUs: 300_000 },
    ]);
  });
});
