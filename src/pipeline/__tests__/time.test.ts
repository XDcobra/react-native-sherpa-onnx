import { framesToUs, samplesToUs, spanDurationUs, usToFrames } from '../time';

describe('pipeline time helpers', () => {
  it('floors samples to whole µs like native', () => {
    // 16001 / 16000 s = 1 000 062.5 µs
    expect(samplesToUs(16001, 16000)).toBe(1_000_062);
    expect(framesToUs(16001, 16000)).toBe(1_000_062);
    expect(samplesToUs(48000, 16000)).toBe(3_000_000);
    expect(samplesToUs(1, 3)).toBe(333_333);
  });

  it('returns 0 for a non-positive rate', () => {
    expect(samplesToUs(100, 0)).toBe(0);
    expect(samplesToUs(100, -1)).toBe(0);
  });

  it('rounds µs to the nearest frame', () => {
    expect(usToFrames(1_000_062, 16000)).toBe(16001);
    expect(usToFrames(500_000, 16000)).toBe(8000);
    expect(usToFrames(31, 16000)).toBe(0);
    expect(usToFrames(32, 16000)).toBe(1);
  });

  describe('spanDurationUs', () => {
    const span = { startSample: 0, endSample: 16001, sampleRate: 16000 };

    it('prefers a positive durationUs', () => {
      expect(spanDurationUs({ ...span, durationUs: 1_234_000 })).toBe(
        1_234_000
      );
    });

    it('derives (floor) from samples when durationUs is missing, zero or not finite', () => {
      expect(spanDurationUs(span)).toBe(1_000_062);
      expect(spanDurationUs({ ...span, durationUs: 0 })).toBe(1_000_062);
      expect(spanDurationUs({ ...span, durationUs: NaN })).toBe(1_000_062);
    });

    it('is 0 without a sample rate', () => {
      expect(spanDurationUs({ ...span, sampleRate: 0 })).toBe(0);
    });
  });
});
