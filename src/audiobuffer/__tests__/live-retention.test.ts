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

import { createEmptyLiveAudioBuffer } from '../index';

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
      durationMs: 0,
    });
  });

  it('sends the maxSeconds cap and the path trim cap to native', async () => {
    await createEmptyLiveAudioBuffer({
      retention: { mode: 'maxSeconds', seconds: 30 },
    });
    expect(mockNative.createEmptyLiveAudioBuffer).toHaveBeenLastCalledWith(
      expect.objectContaining({
        retentionMode: 'maxSeconds',
        retentionSeconds: 30,
      })
    );
    await createEmptyLiveAudioBuffer({
      retention: { mode: 'path', path: '/tmp/a.wav', trim: { maxSeconds: 5 } },
    });
    expect(mockNative.createEmptyLiveAudioBuffer).toHaveBeenLastCalledWith(
      expect.objectContaining({
        retentionMode: 'path',
        retentionTrim: 'maxSeconds',
        retentionTrimMaxSeconds: 5,
      })
    );
  });

  it('rejects a cap that is not a finite number > 0 before native', async () => {
    for (const seconds of [0, -2, Number.NaN, Number.POSITIVE_INFINITY]) {
      await expect(
        createEmptyLiveAudioBuffer({
          retention: { mode: 'maxSeconds', seconds },
        })
      ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT/);
      await expect(
        createEmptyLiveAudioBuffer({
          retention: {
            mode: 'path',
            path: '/tmp/a.wav',
            trim: { maxSeconds: seconds },
          },
        })
      ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT/);
    }
    expect(mockNative.createEmptyLiveAudioBuffer).not.toHaveBeenCalled();
  });
});
