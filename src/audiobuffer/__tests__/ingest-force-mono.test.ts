jest.mock('react-native', () => {
  const mockNative = {
    startFileIngestToLiveBuffer: jest.fn(),
    cancelDecode: jest.fn(),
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

import { ingestFileToLiveAudioBuffer } from '../index';

describe('ingestFileToLiveAudioBuffer forceMono', () => {
  const liveBufferId = 'live_11111111-1111-1111-1111-111111111111';
  const source = { type: 'fs', path: '/tmp/a.wav' } as any;
  const mockNative = (
    jest.requireMock('react-native') as {
      __mockNative: { startFileIngestToLiveBuffer: jest.Mock };
    }
  ).__mockNative;

  beforeEach(() => {
    mockNative.startFileIngestToLiveBuffer.mockReset();
    mockNative.startFileIngestToLiveBuffer.mockResolvedValue({
      ingestId: 'ingest_1',
    });
  });

  it('rejects forceMono: false (live buffers are mono-only)', async () => {
    await expect(
      ingestFileToLiveAudioBuffer(liveBufferId as any, source, {
        forceMono: false as any,
      })
    ).rejects.toMatchObject({ code: 'AUDIO_INVALID_ARGUMENT' });
    expect(mockNative.startFileIngestToLiveBuffer).not.toHaveBeenCalled();
  });

  it('still starts with the default (mono downmix)', async () => {
    await ingestFileToLiveAudioBuffer(liveBufferId as any, source);
    expect(mockNative.startFileIngestToLiveBuffer).toHaveBeenCalledTimes(1);
    expect(mockNative.startFileIngestToLiveBuffer.mock.calls[0][3]).toBe(true);
  });

  it('asks the native ingest for the live buffer rate when no rate is given', async () => {
    await ingestFileToLiveAudioBuffer(liveBufferId as any, source);
    expect(mockNative.startFileIngestToLiveBuffer.mock.calls[0][2]).toBe(0);
    await ingestFileToLiveAudioBuffer(liveBufferId as any, source, {
      targetSampleRateHz: 0,
    });
    expect(mockNative.startFileIngestToLiveBuffer.mock.calls[1][2]).toBe(0);
  });

  it('passes an explicit rate on (the native side checks it against the buffer)', async () => {
    await ingestFileToLiveAudioBuffer(liveBufferId as any, source, {
      targetSampleRateHz: 44100,
    });
    expect(mockNative.startFileIngestToLiveBuffer.mock.calls[0][2]).toBe(44100);
  });

  it('rejects a rate that differs from the rate of a live ref', async () => {
    const ref = {
      bufferId: liveBufferId,
      info: { sampleRate: 44100 },
      unsubscribeEvents: () => {},
    } as any;
    await expect(
      ingestFileToLiveAudioBuffer(ref, source, { targetSampleRateHz: 16000 })
    ).rejects.toMatchObject({ code: 'AUDIO_INVALID_ARGUMENT' });
    expect(mockNative.startFileIngestToLiveBuffer).not.toHaveBeenCalled();
    await ingestFileToLiveAudioBuffer(ref, source, {
      targetSampleRateHz: 44100,
    });
    expect(mockNative.startFileIngestToLiveBuffer).toHaveBeenCalledTimes(1);
  });

  it('rejects a negative or non-finite rate', async () => {
    for (const bad of [-1, Number.NaN, Number.POSITIVE_INFINITY]) {
      await expect(
        ingestFileToLiveAudioBuffer(liveBufferId as any, source, {
          targetSampleRateHz: bad,
        })
      ).rejects.toMatchObject({ code: 'AUDIO_INVALID_ARGUMENT' });
    }
    expect(mockNative.startFileIngestToLiveBuffer).not.toHaveBeenCalled();
  });
});
