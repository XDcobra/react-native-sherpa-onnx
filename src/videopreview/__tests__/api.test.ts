jest.mock('../../videobuffer', () => ({
  resolvePipelineVideoBufferId: (source: unknown) => {
    if (typeof source === 'string') return source;
    const s = source as { bufferId?: string };
    if (s?.bufferId) return s.bufferId;
    throw new Error('VIDEO_INVALID_ARGUMENT: malformed video buffer id');
  },
}));

jest.mock('react-native', () => {
  const listeners: Array<(event: unknown) => void> = [];
  const mockNative = {
    createVideoPreviewPlayer: jest.fn(),
    videoPreviewPlay: jest.fn(async () => undefined),
    videoPreviewPause: jest.fn(async () => undefined),
    videoPreviewSeek: jest.fn(async () => ({
      status: 'completed',
      requestedMs: 0,
      actualMs: 0,
    })),
    videoPreviewSeekToLiveEdge: jest.fn(async () => ({
      status: 'completed',
      requestedMs: 0,
      actualMs: 0,
    })),
    videoPreviewStepFrame: jest.fn(async () => ({
      status: 'completed',
      requestedMs: 0,
      actualMs: 0,
    })),
    videoPreviewSetVolume: jest.fn(async () => undefined),
    videoPreviewSetMuted: jest.fn(async () => undefined),
    videoPreviewSetLoop: jest.fn(async () => undefined),
    videoPreviewSnapshot: jest.fn(),
    releaseVideoPreviewPlayer: jest.fn(async () => undefined),
  };
  return {
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener(_event: string, cb: (event: unknown) => void) {
        listeners.push(cb);
        return {
          remove: () => {
            const i = listeners.indexOf(cb);
            if (i >= 0) listeners.splice(i, 1);
          },
        };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    Platform: { OS: 'ios' },
    requireNativeComponent: () => 'View',
    View: 'View',
    __mockNative: mockNative,
    __emit: (e: unknown) => {
      for (const cb of listeners) cb(e);
    },
  };
});

import {
  createVideoPreviewPlayer,
  VideoPreviewError,
  VideoPreviewErrorCode,
} from '../index';
import { __resetVideoPreviewEventsForTests, mapNative } from '../events';

const rn = jest.requireMock('react-native') as {
  __mockNative: {
    createVideoPreviewPlayer: jest.Mock;
    videoPreviewPlay: jest.Mock;
    videoPreviewPause: jest.Mock;
    videoPreviewSeek: jest.Mock;
    videoPreviewSeekToLiveEdge: jest.Mock;
    videoPreviewStepFrame: jest.Mock;
    videoPreviewSetVolume: jest.Mock;
    videoPreviewSetMuted: jest.Mock;
    videoPreviewSetLoop: jest.Mock;
    videoPreviewSnapshot: jest.Mock;
    releaseVideoPreviewPlayer: jest.Mock;
  };
  __emit: (e: unknown) => void;
};
const mockNative = rn.__mockNative;

const OFF = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';

function snapshot(over: Record<string, unknown> = {}) {
  return {
    playerId: 'vprev_1',
    bufferId: OFF,
    bufferKind: 'offlineVideoBuffer',
    state: 'ready',
    positionMs: 0,
    durationMs: 5000,
    seekableRange: { startMs: 0, endMs: 5000 },
    liveEdgeMs: null,
    atLiveEdge: false,
    playbackRate: 1,
    videoAttached: false,
    audio: { status: 'playing', codec: 'aac', sampleRate: 48000, channels: 2 },
    stats: {
      framesRendered: 0,
      framesDropped: 0,
      audioUnderruns: 0,
      avOffsetMs: 0,
    },
    ...over,
  };
}

describe('videopreview api', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    __resetVideoPreviewEventsForTests();
    mockNative.createVideoPreviewPlayer.mockResolvedValue(snapshot());
    mockNative.videoPreviewSnapshot.mockResolvedValue(snapshot());
  });

  it('rejects invalid volume', async () => {
    await expect(
      createVideoPreviewPlayer(OFF, { volume: 2 })
    ).rejects.toBeInstanceOf(VideoPreviewError);
  });

  it('rejects inverted live latency', async () => {
    await expect(
      createVideoPreviewPlayer(OFF, {
        live: { targetLatencyMs: 3000, maxLatencyMs: 1000 },
      })
    ).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
    });
  });

  it('creates a branded player and plays', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    expect(p.playerId).toBe('vprev_1');
    expect(p.initialSnapshot.state).toBe('ready');
    await p.play();
    expect(mockNative.videoPreviewPlay).toHaveBeenCalled();
    await p.setLoop(true);
    expect(mockNative.videoPreviewSetLoop).toHaveBeenCalledWith(
      'vprev_1',
      true
    );
    await p.destroy();
    await expect(p.play()).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_RELEASED,
    });
  });

  it('play twice and pause twice resolve without error and without onError', async () => {
    const onError = jest.fn();
    const p = await createVideoPreviewPlayer(OFF, { onError });
    await expect(p.play()).resolves.toBeUndefined();
    await expect(p.play()).resolves.toBeUndefined();
    await expect(p.pause()).resolves.toBeUndefined();
    await expect(p.pause()).resolves.toBeUndefined();
    expect(mockNative.videoPreviewPlay).toHaveBeenCalledTimes(2);
    expect(mockNative.videoPreviewPause).toHaveBeenCalledTimes(2);
    expect(onError).not.toHaveBeenCalled();
  });

  it('play and pause on a failed or released player still reject', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    mockNative.videoPreviewPlay.mockRejectedValueOnce({
      code: 'VIDEO_PREVIEW_INVALID_STATE',
      message: 'cannot play in state error',
    });
    await expect(p.play()).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE,
    });
    await p.destroy();
    await expect(p.pause()).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_RELEASED,
    });
  });

  it('fires onAudioUnavailable for create-time unsupported audio', async () => {
    mockNative.createVideoPreviewPlayer.mockResolvedValue(
      snapshot({
        audio: {
          status: 'unavailable',
          reason: 'unsupportedCodec',
          code: 'VIDEO_AUDIO_CODEC_UNSUPPORTED',
          codec: 'ac3',
        },
      })
    );
    const onAudioUnavailable = jest.fn();
    const p = await createVideoPreviewPlayer(OFF, { onAudioUnavailable });
    expect(onAudioUnavailable).toHaveBeenCalledWith(
      expect.objectContaining({
        type: 'audioUnavailable',
        reason: 'unsupportedCodec',
        codec: 'ac3',
        videoContinues: true,
      })
    );
    expect(p.initialSnapshot.audio.status).toBe('unavailable');
  });

  it('replays play on ended after setLoop(true) mid-playback', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    await p.play();
    mockNative.videoPreviewPlay.mockClear();
    await p.setLoop(true);
    expect(mockNative.videoPreviewSetLoop).toHaveBeenCalledWith(
      'vprev_1',
      true
    );
    rn.__emit({
      playerId: 'vprev_1',
      type: 'ended',
      payload: {},
    });
    await Promise.resolve();
    await Promise.resolve();
    expect(mockNative.videoPreviewPlay).toHaveBeenCalled();
    await p.destroy();
  });

  it('does not replay on ended when loop is off', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    await p.play();
    mockNative.videoPreviewPlay.mockClear();
    rn.__emit({
      playerId: 'vprev_1',
      type: 'ended',
      payload: {},
    });
    await Promise.resolve();
    await Promise.resolve();
    expect(mockNative.videoPreviewPlay).not.toHaveBeenCalled();
    await p.destroy();
  });

  it('sends startAtMs, live and volume to the native create', async () => {
    await createVideoPreviewPlayer(OFF, {
      startAtMs: 1500,
      live: { startAt: 'oldest', targetLatencyMs: 500, maxLatencyMs: 1500 },
      volume: 0.25,
    });
    expect(mockNative.createVideoPreviewPlayer).toHaveBeenCalledWith(
      OFF,
      expect.objectContaining({
        startAtMs: 1500,
        live: { startAt: 'oldest', targetLatencyMs: 500, maxLatencyMs: 1500 },
        volume: 0.25,
      })
    );
  });

  it('sends only the documented create options to native', async () => {
    // Unknown keys stay in JS.
    await createVideoPreviewPlayer(OFF, {
      notAnOption: true,
      volume: 0.5,
    } as unknown as Parameters<typeof createVideoPreviewPlayer>[1]);
    const sent = mockNative.createVideoPreviewPlayer.mock.calls.at(-1)?.[1];
    expect(sent).not.toHaveProperty('notAnOption');
    expect(Object.keys(sent ?? {}).sort()).toEqual(
      [
        'audio',
        'decodePolicy',
        'live',
        'loop',
        'muted',
        'pauseOnBackground',
        'progressIntervalMs',
        'startAtMs',
        'volume',
      ].sort()
    );
  });

  it('rejects non-finite volume and live latencies', async () => {
    // NaN / Infinity cannot cross as JSON: the native side would lose every option.
    for (const options of [
      { volume: Number.NaN },
      { live: { targetLatencyMs: Number.NaN } },
      { live: { maxLatencyMs: Number.POSITIVE_INFINITY } },
    ]) {
      await expect(
        createVideoPreviewPlayer(OFF, options)
      ).rejects.toMatchObject({
        code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
      });
    }
    expect(mockNative.createVideoPreviewPlayer).not.toHaveBeenCalled();
  });

  it('resolves the native seek results of seekBy and stepFrame', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    mockNative.videoPreviewSeek.mockResolvedValueOnce({
      status: 'completed',
      requestedMs: 2500,
      actualMs: 2500,
    });
    await expect(p.seekBy(500)).resolves.toEqual({
      status: 'completed',
      requestedMs: 2500,
      actualMs: 2500,
    });
    expect(mockNative.videoPreviewSeek).toHaveBeenCalledWith(
      'vprev_1',
      500,
      'exact',
      true,
      expect.any(String)
    );
    mockNative.videoPreviewStepFrame.mockResolvedValueOnce({
      status: 'completed',
      requestedMs: 2533,
      actualMs: 2533,
    });
    await expect(p.stepFrame(1)).resolves.toMatchObject({ actualMs: 2533 });
    await p.destroy();
  });

  it('passes clamped and superseded seek results through, times as numbers', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    mockNative.videoPreviewSeek.mockResolvedValueOnce({
      status: 'superseded',
      requestedMs: 1000,
      actualMs: 2000,
    });
    mockNative.videoPreviewSeek.mockResolvedValueOnce({
      status: 'clamped',
      requestedMs: '-500',
      actualMs: '0',
    });
    const [first, second] = await Promise.all([p.seekTo(1000), p.seekTo(-500)]);
    expect(first).toEqual({
      status: 'superseded',
      requestedMs: 1000,
      actualMs: 2000,
    });
    expect(second).toEqual({
      status: 'clamped',
      requestedMs: -500,
      actualMs: 0,
    });
    await p.destroy();
  });

  it('a release during a seek rejects it without onError', async () => {
    const onError = jest.fn();
    const p = await createVideoPreviewPlayer(OFF, { onError });
    let rejectSeek: (e: unknown) => void = () => undefined;
    mockNative.videoPreviewSeek.mockImplementationOnce(
      () =>
        new Promise((_resolve, reject) => {
          rejectSeek = reject;
        })
    );
    const seek = p.seekTo(1000);
    await p.destroy();
    rejectSeek(
      Object.assign(new Error('released'), { code: 'VIDEO_PREVIEW_RELEASED' })
    );
    await expect(seek).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_RELEASED,
    });
    expect(onError).not.toHaveBeenCalled();
  });

  it('sends a fractional seek target unchanged', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    mockNative.videoPreviewSeek.mockResolvedValueOnce({
      status: 'completed',
      requestedMs: 1533.333,
      actualMs: 1533.333,
    });
    await expect(p.seekTo(1533.333)).resolves.toEqual({
      status: 'completed',
      requestedMs: 1533.333,
      actualMs: 1533.333,
    });
    expect(mockNative.videoPreviewSeek).toHaveBeenCalledWith(
      'vprev_1',
      1533.333,
      'exact',
      false,
      expect.any(String)
    );
    await p.destroy();
  });

  it('delivers liveEdgeResync with the lag and the new position', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    const seen: unknown[] = [];
    const off = p.addListener('liveEdgeResync', (e) => seen.push(e));
    rn.__emit({
      playerId: 'vprev_1',
      type: 'liveEdgeResync',
      payload: { lagMs: 4400, newMs: 4500 },
    });
    expect(seen).toEqual([
      { type: 'liveEdgeResync', lagMs: 4400, newMs: 4500 },
    ]);
    off();
    await p.destroy();
  });
});

describe('videopreview events', () => {
  it('parses each event variant', () => {
    expect(
      mapNative({
        playerId: 'p',
        type: 'ended',
        payload: {},
      })
    ).toEqual({ type: 'ended' });
    expect(
      mapNative({
        playerId: 'p',
        type: 'stateChanged',
        payload: { state: 'playing', previousState: 'ready', positionMs: 0 },
      })
    ).toMatchObject({ type: 'stateChanged', state: 'playing' });
    expect(
      mapNative({
        playerId: 'p',
        type: 'audioUnavailable',
        payload: JSON.stringify({
          reason: 'absent',
          code: 'VIDEO_NO_AUDIO_TRACK',
          message: 'no audio',
        }),
      })
    ).toMatchObject({ type: 'audioUnavailable', reason: 'absent' });
  });

  it('parses seekCompleted with the request, the status and the mode', () => {
    expect(
      mapNative({
        playerId: 'p',
        type: 'seekCompleted',
        payload: JSON.stringify({
          result: { status: 'clamped', requestedMs: -500, actualMs: 0 },
          mode: 'keyframe',
        }),
      })
    ).toEqual({
      type: 'seekCompleted',
      result: { status: 'clamped', requestedMs: -500, actualMs: 0 },
      mode: 'keyframe',
    });
    expect(
      mapNative({
        playerId: 'p',
        type: 'seekCompleted',
        payload: {
          result: { status: 'completed', requestedMs: 1010, actualMs: 999.99 },
        },
      })
    ).toEqual({
      type: 'seekCompleted',
      result: { status: 'completed', requestedMs: 1010, actualMs: 999.99 },
      mode: 'exact',
    });
  });

  it('parses buffering states and positionEvicted', () => {
    expect(
      mapNative({
        playerId: 'p',
        type: 'stateChanged',
        payload: {
          state: 'buffering',
          previousState: 'playing',
          positionMs: 7966.567,
        },
      })
    ).toEqual({
      type: 'stateChanged',
      state: 'buffering',
      previousState: 'playing',
      positionMs: 7966.567,
    });
    expect(
      mapNative({
        playerId: 'p',
        type: 'positionEvicted',
        payload: { previousMs: 0, newMs: 2999.97 },
      })
    ).toEqual({ type: 'positionEvicted', previousMs: 0, newMs: 2999.97 });
  });

  it('drops unknown types', () => {
    expect(mapNative({ playerId: 'p', type: 'nope', payload: {} })).toBeNull();
  });

  it('parses Android emitNative JSON string wrapper', () => {
    expect(
      mapNative(
        JSON.stringify({
          type: 'progress',
          playerId: 'p',
          liveBufferId: 'p',
          payload: JSON.stringify({
            positionMs: 1200,
            seekableRange: { startMs: 0, endMs: 5000 },
            nativeTimestampMs: 1,
          }),
        })
      )
    ).toMatchObject({ type: 'progress', positionMs: 1200 });
  });
});
