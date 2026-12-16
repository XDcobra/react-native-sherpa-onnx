import { framesToUs, samplesToUs, spanDurationUs, usToFrames } from '../time';
import framesToUsCases from '../../../test/fixtures/audiobuffer/frames-to-us.json';

describe('pipeline time helpers', () => {
  it.each(framesToUsCases)(
    'converts $frames frames at $sampleRate Hz to $expectedUs whole µs',
    ({ frames, sampleRate, expectedUs, expectedFrame }) => {
      expect(framesToUs(frames, sampleRate)).toBe(expectedUs);
      expect(samplesToUs(frames, sampleRate)).toBe(expectedUs);
      expect(usToFrames(expectedUs, sampleRate)).toBe(expectedFrame);
    }
  );

  it('ceils µs to frames with a tolerance at exact boundaries', () => {
    expect(usToFrames(32, 16000)).toBe(1);
    expect(usToFrames(62.50000000001, 16000)).toBe(1);
    expect(usToFrames(62.51, 16000)).toBe(2);
    expect(usToFrames(3_000_000 / 44100, 44100)).toBe(3);
  });

  it.each([8000, 16000, 22050, 44100, 48000])(
    'round-trips every frame in a second at %i Hz',
    (sampleRate) => {
      let frame = 0;
      for (; frame <= sampleRate; frame++) {
        if (usToFrames(framesToUs(frame, sampleRate), sampleRate) !== frame) {
          break;
        }
      }
      expect(frame).toBe(sampleRate + 1);
    }
  );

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
