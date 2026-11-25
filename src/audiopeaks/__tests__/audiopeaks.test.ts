jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releasePipelineImageBuffer: jest.fn(),
  getOfflineImageBufferInfo: jest.fn(async (id: string) => ({ bufferId: id })),
}));

jest.mock('react-native', () => {
  const mockNative = {
    computeAudioPeaks: jest.fn(),
    cancelAudioPeaks: jest.fn(),
    releaseAudioPeaks: jest.fn(),
    getAudioPeaksStats: jest.fn(),
    renderAudioPeaksImage: jest.fn(),
  };
  return {
    Platform: { OS: 'android' },
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener(): { remove: () => void } {
        return { remove: () => {} };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
  };
});

import { computeAudioPeaks, getAudioPeaksStats } from '../index';

const OFF = 'off_11111111-2222-3333-4444-555555555555';
const VIDEO = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';

type MockNative = {
  computeAudioPeaks: jest.Mock;
  cancelAudioPeaks: jest.Mock;
  releaseAudioPeaks: jest.Mock;
  getAudioPeaksStats: jest.Mock;
  renderAudioPeaksImage: jest.Mock;
};
const native = (
  jest.requireMock('react-native') as { __mockNative: MockNative }
).__mockNative;

function reply(over: Record<string, unknown> = {}) {
  return {
    peaksId: 'pk_1',
    bucketCount: 6,
    bucketUs: 100000,
    channels: 2,
    sampleRate: 48000,
    durationUs: 600000,
    startUs: 0,
    byteLength: 6 * 4 * 4,
    computeMs: 12.5,
    workingBytes: 4096,
    decodedFrames: 28800,
    ...over,
  };
}

/** JSI mock: bucket b holds [-b, b, -2b, 2b] per channel pair, like a ramp. */
function installJsi() {
  const copy = jest.fn(
    (
      _id: string,
      from: number,
      dest: ArrayBuffer,
      byteOffset: number,
      count: number,
      merge: number
    ) => {
      const total = 6;
      const groups = Math.max(0, Math.ceil((total - from) / merge));
      const n = Math.min(count, groups);
      const out = new Float32Array(dest, byteOffset, n * 4);
      for (let j = 0; j < n; j++) {
        const last = Math.min(from + j * merge + merge, total) - 1;
        out.set([-last, last, -2 * last, 2 * last], j * 4);
      }
      return n;
    }
  );
  globalThis.__SherpaOnnxJSI = {
    copyAudioPeaksInto: copy,
  } as unknown as NonNullable<typeof globalThis.__SherpaOnnxJSI>;
  return copy;
}

beforeEach(() => {
  native.computeAudioPeaks.mockReset().mockResolvedValue(reply());
  native.cancelAudioPeaks.mockReset().mockResolvedValue(undefined);
  native.releaseAudioPeaks.mockReset().mockResolvedValue(undefined);
  native.getAudioPeaksStats.mockReset();
  native.renderAudioPeaksImage.mockReset();
});

afterEach(() => {
  globalThis.__SherpaOnnxJSI = undefined;
});

describe('computeAudioPeaks request', () => {
  it('sends a small request: the source and six numbers, never samples', async () => {
    const peaks = await computeAudioPeaks(
      { buffer: OFF },
      { bucketUs: 100000, channels: 2, fromUs: 500, toUs: 900000.4 }
    );
    expect(native.computeAudioPeaks).toHaveBeenCalledTimes(1);
    const req = native.computeAudioPeaks.mock.calls[0][0];
    expect(req.kind).toBe(0);
    expect(req.ref).toBe(OFF);
    expect(req.numbers).toEqual([2, 100000, 0, 500, 900000, 0]);
    expect(typeof req.operationId).toBe('string');
    expect(peaks.bucketCount).toBe(6);
    expect(peaks.byteLength).toBe(96);
    expect(peaks.floatsPerBucket).toBe(4);
    expect(peaks.computeMs).toBe(12.5);
  });

  it('encodes files, videos and the buckets mode', async () => {
    await computeAudioPeaks(
      { file: { kind: 'fs', path: '/a.wav' } as never },
      { buckets: 400 }
    );
    let req = native.computeAudioPeaks.mock.calls[0][0];
    expect(req.kind).toBe(1);
    expect(req.file).toEqual({ kind: 'fs', path: '/a.wav' });
    expect(req.numbers).toEqual([1, 0, 400, 0, -1, 0]);
    await computeAudioPeaks({ video: VIDEO }, { buckets: 10, maxBuckets: 20 });
    req = native.computeAudioPeaks.mock.calls[1][0];
    expect(req.kind).toBe(2);
    expect(req.ref).toBe(VIDEO);
    expect(req.numbers[5]).toBe(20);
  });

  it('rejects bad options before the native call', async () => {
    const bad: Array<[unknown, unknown, RegExp]> = [
      [{ buffer: OFF }, {}, /exactly one/],
      [{ buffer: OFF }, { bucketUs: 1000, buckets: 5 }, /exactly one/],
      [{ buffer: OFF }, { bucketUs: 0 }, /bucketUs/],
      [{ buffer: OFF }, { bucketUs: 1000, channels: 3 }, /channels/],
      [{ buffer: OFF }, { buckets: 5, fromUs: -1 }, /fromUs/],
      [{ file: null }, { buckets: 5 }, /FileSource/],
      [{}, { buckets: 5 }, /needs file, buffer or video/],
      [{ video: VIDEO, track: 1 }, { buckets: 5 }, /track/],
    ];
    for (const [source, options, message] of bad) {
      await expect(
        computeAudioPeaks(source as never, options as never)
      ).rejects.toThrow(message);
    }
    expect(native.computeAudioPeaks).not.toHaveBeenCalled();
  });

  it('passes native failures through with their code', async () => {
    native.computeAudioPeaks.mockRejectedValue(
      Object.assign(new Error('too many'), { code: 'AUDIO_PEAKS_TOO_LARGE' })
    );
    await expect(
      computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 })
    ).rejects.toMatchObject({ code: 'AUDIO_PEAKS_TOO_LARGE' });
  });

  it('cancels the native computation when the signal aborts', async () => {
    const ctl = new AbortController();
    let resolveNative: (v: unknown) => void = () => {};
    native.computeAudioPeaks.mockReturnValue(
      new Promise((r) => {
        resolveNative = r;
      })
    );
    const pending = computeAudioPeaks(
      { buffer: OFF },
      { bucketUs: 1000, signal: ctl.signal }
    );
    ctl.abort();
    const opId = native.computeAudioPeaks.mock.calls[0][0].operationId;
    expect(native.cancelAudioPeaks).toHaveBeenCalledWith(opId);
    resolveNative(reply());
    // The native side finished anyway: the result is released, the call rejects.
    await expect(pending).rejects.toMatchObject({
      code: 'AUDIO_PEAKS_CANCELLED',
    });
    expect(native.releaseAudioPeaks).toHaveBeenCalledWith(reply().peaksId);
    await expect(
      computeAudioPeaks({ buffer: OFF }, { bucketUs: 1000, signal: ctl.signal })
    ).rejects.toMatchObject({ code: 'AUDIO_PEAKS_CANCELLED' });
  });
});

describe('copyInto', () => {
  it('fills the caller array in place and returns the buckets written', async () => {
    const copy = installJsi();
    const peaks = await computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 });
    const dest = new Float32Array(3 * 4);
    expect(peaks.copyInto(dest, { fromBucket: 2 })).toBe(3);
    expect(Array.from(dest.subarray(0, 4))).toEqual([-2, 2, -4, 4]);
    expect(Array.from(dest.subarray(8, 12))).toEqual([-4, 4, -8, 8]);
    expect(copy).toHaveBeenCalledWith('pk_1', 2, dest.buffer, 0, 3, 1);
  });

  it('writes into a subarray at its offset', async () => {
    const copy = installJsi();
    const peaks = await computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 });
    const big = new Float32Array(20).fill(-9);
    const view = big.subarray(4, 12);
    expect(peaks.copyInto(view)).toBe(2);
    expect(copy).toHaveBeenCalledWith('pk_1', 0, big.buffer, 16, 2, 1);
    expect(big[3]).toBe(-9);
    expect(big[12]).toBe(-9);
  });

  it('asks for merged buckets and clamps to what the peaks have', async () => {
    const copy = installJsi();
    const peaks = await computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 });
    const dest = new Float32Array(10 * 4);
    expect(peaks.copyInto(dest, { mergeBuckets: 4 })).toBe(2);
    expect(copy).toHaveBeenCalledWith('pk_1', 0, dest.buffer, 0, 2, 4);
    expect(peaks.copyInto(dest, { fromBucket: 6 })).toBe(0);
  });

  it('read allocates exactly the slice', async () => {
    installJsi();
    const peaks = await computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 });
    const all = peaks.read();
    expect(all.length).toBe(6 * 4);
    expect(all[4]).toBe(-1);
    expect(peaks.read({ fromBucket: 4, bucketCount: 10 }).length).toBe(2 * 4);
    expect(peaks.read({ mergeBuckets: 3 }).length).toBe(2 * 4);
  });

  it('rejects a non-Float32Array and bad ranges', async () => {
    installJsi();
    const peaks = await computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 });
    expect(() => peaks.copyInto(new Float64Array(8) as never)).toThrow(
      /Float32Array/
    );
    expect(() =>
      peaks.copyInto(new Float32Array(8), { fromBucket: -1 })
    ).toThrow(/fromBucket/);
    expect(() =>
      peaks.copyInto(new Float32Array(8), { mergeBuckets: 0 })
    ).toThrow(/mergeBuckets/);
  });

  it('fails clearly without the JSI function and after release', async () => {
    globalThis.__SherpaOnnxJSI = {} as never;
    const peaks = await computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 });
    expect(() => peaks.copyInto(new Float32Array(8))).toThrow(
      /copyAudioPeaksInto is not available/
    );
    installJsi();
    await peaks.release();
    await peaks.release();
    expect(native.releaseAudioPeaks).toHaveBeenCalledTimes(1);
    expect(native.releaseAudioPeaks).toHaveBeenCalledWith('pk_1');
    expect(() => peaks.copyInto(new Float32Array(8))).toThrow(
      /AUDIO_PEAKS_NOT_FOUND/
    );
  });
});

describe('getAudioPeaksStats', () => {
  it('reports the native memory held', async () => {
    native.getAudioPeaksStats.mockResolvedValue({ count: 2, bytes: 4096 });
    expect(await getAudioPeaksStats()).toEqual({ count: 2, bytes: 4096 });
  });
});

describe('renderImage', () => {
  it('sends the tile geometry and colours and returns the image buffer', async () => {
    native.renderAudioPeaksImage.mockResolvedValue({
      imageBufferId: 'img_off_1',
      width: 240,
      height: 48,
      images: 3,
    });
    const peaks = await computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 });
    const r = await peaks.renderImage({
      fromBucket: 10,
      bucketsPerImage: 120,
      images: 3,
      width: 240,
      height: 48,
      gain: 2,
      waveColor: '#ff8000',
      backgroundColor: '#000',
    });
    expect(native.renderAudioPeaksImage).toHaveBeenCalledWith(
      'pk_1',
      [10, 120, 3, 240, 48, 2, 255, 128, 0, 0, 0, 0]
    );
    expect(r.image.bufferId).toBe('img_off_1');
    expect(r.images).toBe(3);
  });

  it('rejects bad geometry and colours before the native call', async () => {
    const peaks = await computeAudioPeaks({ buffer: OFF }, { bucketUs: 1 });
    await expect(
      peaks.renderImage({ bucketsPerImage: 0, width: 10, height: 10 })
    ).rejects.toThrow(/bucketsPerImage/);
    await expect(
      peaks.renderImage({ bucketsPerImage: 5, width: 10.5, height: 10 })
    ).rejects.toThrow(/width/);
    await expect(
      peaks.renderImage({
        bucketsPerImage: 5,
        width: 10,
        height: 10,
        waveColor: 'red',
      })
    ).rejects.toThrow(/waveColor/);
    // The image is opaque RGB: no alpha, and the '#' is required.
    await expect(
      peaks.renderImage({
        bucketsPerImage: 5,
        width: 10,
        height: 10,
        waveColor: '#ff800080',
      })
    ).rejects.toMatchObject({
      code: 'AUDIO_PEAKS_INVALID_ARGUMENT',
      message: expect.stringMatching(/waveColor has no alpha/),
    });
    await expect(
      peaks.renderImage({
        bucketsPerImage: 5,
        width: 10,
        height: 10,
        backgroundColor: '000000',
      })
    ).rejects.toMatchObject({ code: 'AUDIO_PEAKS_INVALID_ARGUMENT' });
    expect(native.renderAudioPeaksImage).not.toHaveBeenCalled();
  });
});
