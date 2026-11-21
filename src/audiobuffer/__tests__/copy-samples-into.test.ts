import {
  copyOfflineAudioBufferSamplesInto,
  getOfflineAudioBufferSamplesSlice,
} from '../index';

const OFF = 'off_11111111-1111-1111-1111-111111111111';
const SOURCE = Float32Array.from({ length: 100 }, (_, i) => i / 100);

/** JSI mock backed by SOURCE: copies into the given ArrayBuffer range like native. */
function installJsiMock() {
  const copyInto = jest.fn(
    (
      _id: string,
      start: number,
      dest: ArrayBuffer,
      byteOffset: number,
      frameCount: number
    ) => {
      const n = Math.max(0, Math.min(frameCount, SOURCE.length - start));
      new Float32Array(dest, byteOffset, n).set(
        SOURCE.subarray(start, start + n)
      );
      return n;
    }
  );
  const getSamples = jest.fn(
    (_id: string, start: number, count: number) =>
      SOURCE.slice(start, start + count).buffer
  );
  globalThis.__SherpaOnnxJSI = {
    copyOfflineBufferSamplesInto: copyInto,
    getOfflineBufferSamples: getSamples,
  } as unknown as NonNullable<typeof globalThis.__SherpaOnnxJSI>;
  return { copyInto, getSamples };
}

afterEach(() => {
  globalThis.__SherpaOnnxJSI = undefined;
});

describe('copyOfflineAudioBufferSamplesInto', () => {
  it('fills the caller array in place and returns the frames copied', () => {
    const { copyInto } = installJsiMock();
    const dest = new Float32Array(10);
    expect(copyOfflineAudioBufferSamplesInto(OFF, 20, dest)).toBe(10);
    expect(Array.from(dest)).toEqual(Array.from(SOURCE.subarray(20, 30)));
    expect(copyInto).toHaveBeenCalledWith(OFF, 20, dest.buffer, 0, 10);
  });

  it('writes into a subarray at its offset, leaving the rest alone', () => {
    const { copyInto } = installJsiMock();
    const big = new Float32Array(16).fill(-1);
    const view = big.subarray(4, 12);
    expect(copyOfflineAudioBufferSamplesInto(OFF, 0, view)).toBe(8);
    expect(copyInto).toHaveBeenCalledWith(OFF, 0, big.buffer, 16, 8);
    expect(big[3]).toBe(-1);
    expect(big[4]).toBe(SOURCE[0]);
    expect(big[11]).toBe(SOURCE[7]);
    expect(big[12]).toBe(-1);
  });

  it('copies fewer frames near the end of the buffer', () => {
    installJsiMock();
    const dest = new Float32Array(10).fill(7);
    expect(copyOfflineAudioBufferSamplesInto(OFF, 95, dest)).toBe(5);
    expect(dest[4]).toBe(SOURCE[99]);
    expect(dest[5]).toBe(7);
  });

  it('accepts a buffer ref and reuses one array across calls', () => {
    const { copyInto } = installJsiMock();
    const dest = new Float32Array(4);
    copyOfflineAudioBufferSamplesInto(
      { bufferId: OFF, info: {} } as never,
      0,
      dest
    );
    copyOfflineAudioBufferSamplesInto(
      { bufferId: OFF, info: {} } as never,
      4,
      dest
    );
    expect(copyInto).toHaveBeenCalledTimes(2);
    expect(dest[0]).toBe(SOURCE[4]);
  });

  it('rejects a non-Float32Array dest and a bad startFrame before native', () => {
    const { copyInto } = installJsiMock();
    expect(() =>
      copyOfflineAudioBufferSamplesInto(OFF, 0, new Float64Array(4) as never)
    ).toThrow(/AUDIO_INVALID_ARGUMENT/);
    expect(() =>
      copyOfflineAudioBufferSamplesInto(OFF, -1, new Float32Array(4))
    ).toThrow(/AUDIO_INVALID_ARGUMENT/);
    expect(() =>
      copyOfflineAudioBufferSamplesInto(OFF, 1.5, new Float32Array(4))
    ).toThrow(/AUDIO_INVALID_ARGUMENT/);
    expect(() =>
      copyOfflineAudioBufferSamplesInto(
        'live_x' as never,
        0,
        new Float32Array(4)
      )
    ).toThrow(/AUDIO_INVALID_ARGUMENT/);
    expect(copyInto).not.toHaveBeenCalled();
  });

  it('returns 0 for an empty dest without calling native', () => {
    const { copyInto } = installJsiMock();
    expect(copyOfflineAudioBufferSamplesInto(OFF, 0, new Float32Array(0))).toBe(
      0
    );
    expect(copyInto).not.toHaveBeenCalled();
  });

  it('matches getOfflineAudioBufferSamplesSlice for the same range', () => {
    installJsiMock();
    const dest = new Float32Array(25);
    copyOfflineAudioBufferSamplesInto(OFF, 30, dest);
    expect(Array.from(dest)).toEqual(
      Array.from(getOfflineAudioBufferSamplesSlice(OFF, 30, 25))
    );
  });
});
