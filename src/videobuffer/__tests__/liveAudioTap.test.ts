jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releaseOfflineImageBuffer: jest.fn(),
}));

jest.mock('../../audiobuffer', () => ({
  createEmptyLiveAudioBuffer: jest.fn(),
  finalizeLiveAudioBuffer: jest.fn(),
  releasePipelineAudioBuffer: jest.fn(),
}));

jest.mock('react-native', () => {
  const listeners: Array<(event: unknown) => void> = [];
  const mockNative = {
    getVideoBufferInfo: jest.fn(),
    startLiveVideoAudioTap: jest.fn(),
    stopLiveVideoAudioTap: jest.fn(),
  };
  return {
    Platform: { OS: 'ios' },
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener(
        event: string,
        cb: (event: unknown) => void
      ): { remove: () => void } {
        if (event === 'SherpaOnnxVideoEvent') listeners.push(cb);
        return {
          remove: () => {
            const i = listeners.indexOf(cb);
            if (i >= 0) listeners.splice(i, 1);
          },
        };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
    __emitVideo: (event: unknown) => {
      for (const cb of listeners) cb(event);
    },
  };
});

import {
  createLiveAudioBufferFromLiveVideo,
  subscribeLiveVideoBufferEvents,
} from '../index';
import type { LiveVideoBufferEvent } from '../types';

const LIVE = 'vid_live_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';
const AUDIO = 'live_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';

const rn = jest.requireMock('react-native') as {
  __mockNative: {
    getVideoBufferInfo: jest.Mock;
    startLiveVideoAudioTap: jest.Mock;
    stopLiveVideoAudioTap: jest.Mock;
  };
  __emitVideo: (event: unknown) => void;
};
const audio = jest.requireMock('../../audiobuffer') as {
  createEmptyLiveAudioBuffer: jest.Mock;
  finalizeLiveAudioBuffer: jest.Mock;
  releasePipelineAudioBuffer: jest.Mock;
};

describe('createLiveAudioBufferFromLiveVideo', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    audio.createEmptyLiveAudioBuffer.mockImplementation(async (o) => ({
      bufferId: AUDIO,
      info: { bufferId: AUDIO, sampleRate: o.sampleRate },
    }));
    audio.releasePipelineAudioBuffer.mockResolvedValue(undefined);
    rn.__mockNative.startLiveVideoAudioTap.mockResolvedValue({
      mediaStartMs: 2133.333,
    });
  });

  it('reports the media start native pins, not 0', async () => {
    const tap = await createLiveAudioBufferFromLiveVideo(LIVE);
    expect(tap.mediaStartMs).toBe(2133.333);
    expect(rn.__mockNative.startLiveVideoAudioTap).toHaveBeenCalledWith(
      LIVE,
      AUDIO,
      16000
    );
  });

  it('gives windowSeconds to the tap buffer as its ring', async () => {
    await createLiveAudioBufferFromLiveVideo(LIVE, { windowSeconds: 12 });
    expect(audio.createEmptyLiveAudioBuffer).toHaveBeenCalledWith({
      sampleRate: 16000,
      channelCount: 1,
      ringSeconds: 12,
    });
  });

  it('keeps the clip rate for targetSampleRateHz 0', async () => {
    rn.__mockNative.getVideoBufferInfo.mockResolvedValue({
      bufferId: LIVE,
      kind: 'liveVideoBuffer',
      state: 'recording',
      frameCount: 10,
      audioCodec: 'aac',
      audioDecodable: 'true',
      audioSampleRate: 44100,
      audioChannels: 2,
    });
    await createLiveAudioBufferFromLiveVideo(LIVE, { targetSampleRateHz: 0 });
    expect(audio.createEmptyLiveAudioBuffer).toHaveBeenCalledWith(
      expect.objectContaining({ sampleRate: 44100 })
    );
    expect(rn.__mockNative.startLiveVideoAudioTap).toHaveBeenCalledWith(
      LIVE,
      AUDIO,
      44100
    );
  });

  it('rejects bad options with VIDEO_INVALID_ARGUMENT', async () => {
    for (const options of [
      { targetSampleRateHz: -1 },
      { targetSampleRateHz: Number.NaN },
      { windowSeconds: 0 },
      { windowSeconds: Number.POSITIVE_INFINITY },
    ]) {
      await expect(
        createLiveAudioBufferFromLiveVideo(LIVE, options)
      ).rejects.toThrow(/^VIDEO_INVALID_ARGUMENT/);
    }
    expect(audio.createEmptyLiveAudioBuffer).not.toHaveBeenCalled();
  });

  it('releases the tap buffer when the native tap does not start', async () => {
    rn.__mockNative.startLiveVideoAudioTap.mockRejectedValue(
      Object.assign(new Error('no audio'), { code: 'VIDEO_NO_AUDIO_TRACK' })
    );
    await expect(createLiveAudioBufferFromLiveVideo(LIVE)).rejects.toThrow(
      'no audio'
    );
    expect(audio.releasePipelineAudioBuffer).toHaveBeenCalledWith(
      expect.objectContaining({ bufferId: AUDIO })
    );
  });

  it('delivers audioTapGap with its fields', () => {
    const seen: LiveVideoBufferEvent[] = [];
    const unsub = subscribeLiveVideoBufferEvents(LIVE, (e) => seen.push(e));
    rn.__emitVideo({
      type: 'audioTapGap',
      liveBufferId: LIVE,
      payload: '{"sampleIndex":341,"mediaTimeMs":3200.5,"skippedMs":3178.5}',
    });
    rn.__emitVideo({
      type: 'gopCommitted',
      liveBufferId: LIVE,
      payload: '{"liveEdgeUs":1033333,"frameCount":31}',
    });
    unsub();
    expect(seen[0]).toMatchObject({
      type: 'audioTapGap',
      sampleIndex: 341,
      mediaTimeMs: 3200.5,
      skippedMs: 3178.5,
    });
    expect(seen[1]).toMatchObject({
      type: 'gopCommitted',
      liveEdgeUs: 1033333,
      frameCount: 31,
    });
  });
});
