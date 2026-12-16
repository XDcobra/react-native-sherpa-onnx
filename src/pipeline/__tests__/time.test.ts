import { framesToUs, samplesToUs, spanDurationUs, usToFrames } from '../time';
import framesToUsCases from '../../../test/fixtures/audiobuffer/frames-to-us.json';

describe('pipeline time helpers', () => {
  it.each(framesToUsCases)(
    'converts $frames frames at $sampleRate Hz to $expectedUs whole µs',
    ({ frames, sampleRate, expectedUs }) => {
      expect(framesToUs(frames, sampleRate)).toBe(expectedUs);
      expect(samplesToUs(frames, sampleRate)).toBe(expectedUs);
    }
  );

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
