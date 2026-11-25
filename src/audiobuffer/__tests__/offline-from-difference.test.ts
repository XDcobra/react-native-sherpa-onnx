jest.mock('react-native', () => {
  const mockNative = {
    createOfflineAudioBufferFromDifference: jest.fn(),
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

import { createOfflineAudioBufferFromDifference } from '../index';

describe('createOfflineAudioBufferFromDifference', () => {
  const mixId = 'off_11111111-1111-1111-1111-111111111111';
  const partId = 'off_22222222-2222-2222-2222-222222222222';
  const resultId = 'off_33333333-3333-3333-3333-333333333333';
  const mockNative = (
    jest.requireMock('react-native') as {
      __mockNative: { createOfflineAudioBufferFromDifference: jest.Mock };
    }
  ).__mockNative;

  beforeEach(() => {
    mockNative.createOfflineAudioBufferFromDifference.mockReset();
    mockNative.createOfflineAudioBufferFromDifference.mockResolvedValue({
      bufferId: resultId,
      kind: 'offlinePcmBuffer',
      state: 'immutable',
      sampleRate: 16000,
      channelCount: 1,
      numSamples: 1600,
      durationUs: 100_000,
    });
  });

  it('passes both ids and the default gain to native', async () => {
    const result = await createOfflineAudioBufferFromDifference(mixId, partId);
    expect(
      mockNative.createOfflineAudioBufferFromDifference
    ).toHaveBeenCalledWith(mixId, partId, { gain: 1 });
    expect(result.bufferId).toBe(resultId);
    expect(result.info.numSamples).toBe(1600);
  });

  it('accepts refs and a custom gain', async () => {
    const mixRef = {
      bufferId: mixId,
      info: { bufferId: mixId },
    } as unknown as Parameters<
      typeof createOfflineAudioBufferFromDifference
    >[0];
    await createOfflineAudioBufferFromDifference(mixRef, partId, {
      gain: 0.5,
    });
    expect(
      mockNative.createOfflineAudioBufferFromDifference
    ).toHaveBeenCalledWith(mixId, partId, { gain: 0.5 });
  });

  it('rejects a non-finite gain before calling native', async () => {
    await expect(
      createOfflineAudioBufferFromDifference(mixId, partId, { gain: NaN })
    ).rejects.toThrow('AUDIO_INVALID_ARGUMENT');
    await expect(
      createOfflineAudioBufferFromDifference(mixId, partId, {
        gain: Infinity,
      })
    ).rejects.toThrow('AUDIO_INVALID_ARGUMENT');
    expect(
      mockNative.createOfflineAudioBufferFromDifference
    ).not.toHaveBeenCalled();
  });

  it('rejects malformed or live ids', async () => {
    await expect(
      createOfflineAudioBufferFromDifference('nope', partId)
    ).rejects.toThrow('AUDIO_INVALID_ARGUMENT');
    await expect(
      createOfflineAudioBufferFromDifference(
        mixId,
        'live_44444444-4444-4444-4444-444444444444'
      )
    ).rejects.toThrow('AUDIO_BUFFER_KIND_MISMATCH');
    expect(
      mockNative.createOfflineAudioBufferFromDifference
    ).not.toHaveBeenCalled();
  });

  it('passes native mismatch errors through', async () => {
    const err = Object.assign(new Error('Sample rates differ'), {
      code: 'AUDIO_SAMPLE_RATE_MISMATCH',
    });
    mockNative.createOfflineAudioBufferFromDifference.mockRejectedValue(err);
    await expect(
      createOfflineAudioBufferFromDifference(mixId, partId)
    ).rejects.toMatchObject({ code: 'AUDIO_SAMPLE_RATE_MISMATCH' });
  });
});
