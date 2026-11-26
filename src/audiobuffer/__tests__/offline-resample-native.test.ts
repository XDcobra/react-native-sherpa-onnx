jest.mock('react-native', () => {
  const mockNative = {
    createOfflineAudioBufferFromOffline: jest.fn(),
    installJsi: jest.fn(() => false),
  };
  return {
    NativeEventEmitter: class {
      addListener(): { remove: () => void } {
        return { remove: () => {} };
      }
    },
    NativeModules: { SherpaOnnx: {} },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
  };
});

import {
  createOfflineAudioBufferFromOffline,
  createOfflineAudioBufferFromSamples,
} from '../index';

const OFF = 'off_22222222-2222-2222-2222-222222222222';
const rn = jest.requireMock('react-native') as {
  __mockNative: { createOfflineAudioBufferFromOffline: jest.Mock };
};

describe('createOfflineAudioBufferFromOffline fromUs / toUs', () => {
  beforeEach(() => {
    rn.__mockNative.createOfflineAudioBufferFromOffline.mockReset();
    rn.__mockNative.createOfflineAudioBufferFromOffline.mockResolvedValue({
      bufferId: 'off_33333333-3333-3333-3333-333333333333',
      kind: 'offlinePcmBuffer',
      state: 'immutable',
      sampleRate: 16000,
      channelCount: 1,
      numSamples: 16000,
      durationUs: 1_000_000,
    });
  });

  it('passes the range in µs; native converts with the source rate', async () => {
    await createOfflineAudioBufferFromOffline(OFF, {
      targetSampleRateHz: 16000,
      fromUs: 1_500_123,
      toUs: 2_500_000,
    });
    expect(
      rn.__mockNative.createOfflineAudioBufferFromOffline
    ).toHaveBeenCalledWith(OFF, {
      targetSampleRateHz: 16000,
      fromUs: 1_500_123,
      toUs: 2_500_000,
    });
  });

  it('takes one end alone: the other is the source start / end', async () => {
    await createOfflineAudioBufferFromOffline(OFF, { toUs: 750_001 });
    expect(
      rn.__mockNative.createOfflineAudioBufferFromOffline
    ).toHaveBeenCalledWith(OFF, { toUs: 750_001 });
  });

  it('rejects an empty or negative range before calling native', async () => {
    for (const range of [
      { fromUs: 5000, toUs: 5000 },
      { fromUs: -1, toUs: 5000 },
      { fromUs: 0, toUs: Number.POSITIVE_INFINITY },
      { fromUs: Number.NaN },
    ]) {
      await expect(
        createOfflineAudioBufferFromOffline(OFF, range)
      ).rejects.toThrow(/AUDIO_INVALID_ARGUMENT/);
    }
    expect(
      rn.__mockNative.createOfflineAudioBufferFromOffline
    ).not.toHaveBeenCalled();
  });
});

describe('createOfflineAudioBufferFromSamples resamples natively', () => {
  const calls: unknown[][] = [];
  beforeAll(() => {
    globalThis.__SherpaOnnxJSI = {
      createOfflineFromSamples: (...args: unknown[]) => {
        calls.push(args);
        return JSON.stringify({
          bufferId: OFF,
          kind: 'offlinePcmBuffer',
          state: 'immutable',
          sampleRate: (args[3] as number) || (args[1] as number),
          channelCount: 1,
          numSamples: 1,
          durationUs: 62,
        });
      },
    } as never;
  });
  afterAll(() => {
    globalThis.__SherpaOnnxJSI = undefined;
  });
  beforeEach(() => {
    calls.length = 0;
  });

  it('sends the input untouched with the target rate', () => {
    const samples = new Float32Array(480).fill(0.25);
    const ref = createOfflineAudioBufferFromSamples(samples, 48000, {
      targetSampleRateHz: 16000,
    });
    expect(calls).toHaveLength(1);
    const [buf, rate, channels, target] = calls[0]!;
    expect(new Float32Array(buf as ArrayBuffer)).toHaveLength(480);
    expect(rate).toBe(48000);
    expect(channels).toBe(1);
    expect(target).toBe(16000);
    expect(ref.info.sampleRate).toBe(16000);
  });

  it('keeps the rate with targetSampleRateHz: 0', () => {
    createOfflineAudioBufferFromSamples(new Float32Array(10), 44100, {
      targetSampleRateHz: 0,
    });
    expect(calls[0]![1]).toBe(44100);
    expect(calls[0]![3]).toBe(0);
  });

  it('defaults to 16 kHz like before', () => {
    createOfflineAudioBufferFromSamples(new Float32Array(10), 48000);
    expect(calls[0]![3]).toBe(16000);
  });
});
