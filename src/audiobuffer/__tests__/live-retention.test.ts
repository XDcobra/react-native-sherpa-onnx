jest.mock('react-native', () => {
  const mockNative = {
    createEmptyLiveAudioBuffer: jest.fn(),
  };
  return {
    NativeEventEmitter: class {
      addListener(): { remove: () => void } {
        return { remove: () => {} };
      }
    },
    TurboModuleRegistry: {
      getEnforcing: () => mockNative,
    },
    __mockNative: mockNative,
  };
});

import {
  createEmptyLiveAudioBuffer,
  createOfflineAudioBufferFromLive,
  createOfflineAudioBufferFromOffline,
} from '../index';
import { createSdkSpoolLiveAudioBuffer } from '../liveCreate';

describe('createEmptyLiveAudioBuffer retention', () => {
  const mockNative = (
    jest.requireMock('react-native') as {
      __mockNative: { createEmptyLiveAudioBuffer: jest.Mock };
    }
  ).__mockNative;

  beforeEach(() => {
    jest.clearAllMocks();
    mockNative.createEmptyLiveAudioBuffer.mockResolvedValue({
      bufferId: 'live_33333333-3333-3333-3333-333333333333',
      kind: 'livePcmBuffer',
      state: 'recording',
      sampleRate: 16000,
      channelCount: 1,
      numSamples: 0,
      durationUs: 0,
    });
  });

  it('sends the maxDuration cap and the path trim cap to native', async () => {
    await createEmptyLiveAudioBuffer({
      retention: { mode: 'maxDuration', maxMs: 30_000 },
    });
    expect(mockNative.createEmptyLiveAudioBuffer).toHaveBeenLastCalledWith(
      expect.objectContaining({
        retentionMode: 'maxDuration',
        retentionMs: 30_000,
      })
    );
    await createEmptyLiveAudioBuffer({
      retention: { mode: 'path', path: '/tmp/a.wav', trim: { maxMs: 5_000 } },
    });
    expect(mockNative.createEmptyLiveAudioBuffer).toHaveBeenLastCalledWith(
      expect.objectContaining({
        retentionMode: 'path',
        retentionTrim: 'maxDuration',
        retentionTrimMaxMs: 5_000,
      })
    );
  });

  it('marks only an SDK-internal path spool temporary', async () => {
    const retention = { mode: 'path' as const, path: '/tmp/a.wav' };
    await createEmptyLiveAudioBuffer({ retention });
    expect(
      mockNative.createEmptyLiveAudioBuffer.mock.calls[0]![0]
    ).not.toHaveProperty('retentionTemporary');
    await createSdkSpoolLiveAudioBuffer({ retention });
    expect(mockNative.createEmptyLiveAudioBuffer).toHaveBeenLastCalledWith(
      expect.objectContaining({
        retentionMode: 'path',
        retentionPath: '/tmp/a.wav',
        retentionTemporary: true,
      })
    );
  });

  it('passes a spool that cannot be opened through as AUDIO_SPOOL_UNAVAILABLE', async () => {
    mockNative.createEmptyLiveAudioBuffer.mockRejectedValueOnce(
      Object.assign(new Error('Cannot open the live spool file'), {
        code: 'AUDIO_SPOOL_UNAVAILABLE',
      })
    );
    await expect(
      createEmptyLiveAudioBuffer({
        retention: { mode: 'path', path: '/no/such/dir/a.wav' },
      })
    ).rejects.toMatchObject({ code: 'AUDIO_SPOOL_UNAVAILABLE' });
  });

  it('rejects a negative or non-finite targetSampleRateHz before native', async () => {
    const live = 'live_33333333-3333-3333-3333-333333333333';
    const off = 'off_33333333-3333-3333-3333-333333333333';
    for (const targetSampleRateHz of [
      -1,
      Number.NaN,
      Number.POSITIVE_INFINITY,
    ]) {
      await expect(
        createOfflineAudioBufferFromLive(live, { targetSampleRateHz })
      ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT/);
      await expect(
        createOfflineAudioBufferFromOffline(off, { targetSampleRateHz })
      ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT/);
    }
  });

  it('rejects an empty spool path before native', async () => {
    for (const path of ['', '   ']) {
      await expect(
        createEmptyLiveAudioBuffer({ retention: { mode: 'path', path } })
      ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT/);
      await expect(
        createEmptyLiveAudioBuffer({
          retention: { mode: 'maxDuration', maxMs: 1000, path },
        })
      ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT/);
    }
    expect(mockNative.createEmptyLiveAudioBuffer).not.toHaveBeenCalled();
  });

  it('rejects a cap that is not a finite number > 0 before native', async () => {
    for (const maxMs of [0, -2, Number.NaN, Number.POSITIVE_INFINITY]) {
      await expect(
        createEmptyLiveAudioBuffer({
          retention: { mode: 'maxDuration', maxMs },
        })
      ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT/);
      await expect(
        createEmptyLiveAudioBuffer({
          retention: {
            mode: 'path',
            path: '/tmp/a.wav',
            trim: { maxMs },
          },
        })
      ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT/);
    }
    expect(mockNative.createEmptyLiveAudioBuffer).not.toHaveBeenCalled();
  });
});
