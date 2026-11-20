import { AudioTimelineWriter } from '../audioTimeline';
import type { AudioTimelineFill } from '../audioTimeline';

function ramp(n: number): Float32Array {
  return Float32Array.from({ length: n }, (_, i) => i);
}

function run(
  totalFrames: number,
  fill: AudioTimelineFill,
  crossfadeFrames: number,
  segments: Array<{
    start: number;
    value: number;
    length: number;
    hold?: number;
  }>,
  chunkFrames?: number
): Float32Array {
  const input = ramp(totalFrames);
  const out: number[] = [];
  const writer = new AudioTimelineWriter({
    totalFrames,
    fill,
    crossfadeFrames,
    readInput: (start, count) => input.slice(start, start + count),
    append: (s) => out.push(...s),
    chunkFrames,
  });
  for (const s of segments) {
    writer.addSegment(
      s.start,
      new Float32Array(s.length).fill(s.value),
      s.hold
    );
  }
  writer.finish();
  expect(writer.framesWritten).toBe(totalFrames);
  return Float32Array.from(out);
}

describe('AudioTimelineWriter', () => {
  it('fills gaps with the untouched input', () => {
    const out = run(100, 'input', 0, [{ start: 20, value: 1000, length: 20 }]);
    expect(out).toHaveLength(100);
    expect(Array.from(out.slice(0, 20))).toEqual(Array.from(ramp(20)));
    expect(out.slice(20, 40).every((v) => v === 1000)).toBe(true);
    expect(out[40]).toBe(40);
    expect(out[99]).toBe(99);
  });

  it('fills gaps with silence', () => {
    const out = run(50, 'silence', 0, [{ start: 10, value: 5, length: 10 }]);
    expect(out.slice(0, 10).every((v) => v === 0)).toBe(true);
    expect(out.slice(10, 20).every((v) => v === 5)).toBe(true);
    expect(out.slice(20).every((v) => v === 0)).toBe(true);
  });

  it('crossfades into and out of a segment', () => {
    const out = run(40, 'silence', 4, [{ start: 10, value: 8, length: 20 }]);
    expect(Array.from(out.slice(10, 14))).toEqual([1, 3, 5, 7]);
    expect(out.slice(14, 26).every((v) => v === 8)).toBe(true);
    expect(Array.from(out.slice(26, 30))).toEqual([7, 5, 3, 1]);
    expect(out[30]).toBe(0);
  });

  it('keeps adjacent segments as a hard cut', () => {
    const out = run(30, 'silence', 4, [
      { start: 0, value: 1, length: 15 },
      { start: 15, value: 2, length: 15 },
    ]);
    expect(out[14]).toBe(1);
    expect(out[15]).toBe(2);
    expect(out[29]).toBe(2);
  });

  it('crossfades overlapping segments over the overlap', () => {
    const out = run(50, 'silence', 0, [
      { start: 10, value: 1, length: 20, hold: 5 },
      { start: 25, value: 3, length: 25 },
    ]);
    expect(out[24]).toBe(1);
    // [25, 30): 1 → 3
    expect(Array.from(out.slice(25, 30))).toEqual(
      [1.2, 1.6, 2, 2.4, 2.8].map((v) => Math.fround(v))
    );
    expect(out[30]).toBe(3);
    expect(out[49]).toBe(3);
  });

  it('a segment inside the previous one blends and the previous continues', () => {
    const out = run(40, 'silence', 0, [
      { start: 0, value: 4, length: 40, hold: 40 },
      { start: 10, value: 8, length: 10 },
    ]);
    expect(out).toHaveLength(40);
    expect(out[5]).toBe(4);
    expect(out[25]).toBe(4);
    expect(out[39]).toBe(4);
  });

  it('with no segments the output is the fill of the whole input', () => {
    expect(Array.from(run(10, 'input', 3, []))).toEqual(Array.from(ramp(10)));
    expect(run(10, 'silence', 3, []).every((v) => v === 0)).toBe(true);
  });

  it('cuts a segment that runs past the input end', () => {
    const out = run(20, 'input', 0, [{ start: 15, value: 9, length: 10 }]);
    expect(out).toHaveLength(20);
    expect(out[19]).toBe(9);
  });

  it('reads the input in bounded chunks', () => {
    const reads: number[] = [];
    const input = ramp(100);
    const writer = new AudioTimelineWriter({
      totalFrames: 100,
      fill: 'input',
      crossfadeFrames: 0,
      readInput: (start, count) => {
        reads.push(count);
        return input.slice(start, start + count);
      },
      append: () => {},
      chunkFrames: 16,
    });
    writer.finish();
    expect(Math.max(...reads)).toBeLessThanOrEqual(16);
    expect(writer.framesWritten).toBe(100);
  });
});
