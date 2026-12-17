jest.mock('../../videobuffer/ids', () => ({
  resolvePipelineVideoBufferId: (source: unknown) => {
    if (typeof source === 'string') return source;
    const s = source as { bufferId?: string };
    if (s?.bufferId) return s.bufferId;
    throw new Error('VIDEO_INVALID_ARGUMENT: malformed video buffer id');
  },
}));

jest.mock('../../imagebuffer', () => ({
  getOfflineImageBufferInfo: jest.fn(async (id: string) => ({
    bufferId: id,
    kind: 'offlineImageBuffer',
    state: 'immutable',
    frameCount: 1,
    totalBytes: 12,
    storageKind: 'ram',
  })),
}));

jest.mock('react-native', () => {
  const listeners: Array<(event: unknown) => void> = [];
  const mockNative = {
    videoPreviewCaptureFrame: jest.fn(),
    createVideoPreviewPlayer: jest.fn(),
    videoPreviewPlay: jest.fn(async () => undefined),
    videoPreviewPause: jest.fn(async () => undefined),
    videoPreviewSeek: jest.fn(async () => ({
      status: 'completed',
      requestedUs: 0,
      actualUs: 0,
    })),
    videoPreviewSeekToLiveEdge: jest.fn(async () => ({
      status: 'completed',
      requestedUs: 0,
      actualUs: 0,
    })),
    videoPreviewStepFrame: jest.fn(async () => ({
      status: 'completed',
      requestedUs: 0,
      actualUs: 0,
    })),
    videoPreviewSetVolume: jest.fn(async () => undefined),
    videoPreviewSetMuted: jest.fn(async () => undefined),
    videoPreviewSetLoop: jest.fn(async () => undefined),
    getVideoPreviewPlayerStatus: jest.fn(),
    destroyVideoPreviewPlayer: jest.fn(async () => undefined),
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
    codegenNativeComponent: () => 'View',
    View: 'View',
    __mockNative: mockNative,
    __emit: (e: unknown) => {
      for (const cb of listeners) cb(e);
    },
  };
});

import { createVideoPreviewPlayer, VideoPreviewError } from '../index';
import { VideoPreviewErrorCode } from '../types';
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
    getVideoPreviewPlayerStatus: jest.Mock;
    videoPreviewCaptureFrame: jest.Mock;
    destroyVideoPreviewPlayer: jest.Mock;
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
    positionUs: 0,
    durationUs: 5_000_000,
    seekableRange: { startUs: 0, endUs: 5_000_000 },
    liveEdgeUs: null,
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
    mockNative.getVideoPreviewPlayerStatus.mockResolvedValue(snapshot());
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

  it('passes the renderer option and rejects an unknown one', async () => {
    await createVideoPreviewPlayer(OFF, { renderer: 'compositor' });
    expect(mockNative.createVideoPreviewPlayer).toHaveBeenCalledWith(
      OFF,
      expect.objectContaining({ renderer: 'compositor' })
    );
    await createVideoPreviewPlayer(OFF);
    expect(mockNative.createVideoPreviewPlayer).toHaveBeenLastCalledWith(
      OFF,
      expect.objectContaining({ renderer: 'auto' })
    );
    await expect(
      createVideoPreviewPlayer(OFF, { renderer: 'gpu' as never })
    ).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
    });
  });

  it("accepts 'platform' and refuses the old name", async () => {
    await createVideoPreviewPlayer(OFF, { renderer: 'platform' });
    expect(mockNative.createVideoPreviewPlayer).toHaveBeenLastCalledWith(
      OFF,
      expect.objectContaining({ renderer: 'platform' })
    );
    await expect(
      createVideoPreviewPlayer(OFF, { renderer: 'legacy' as never })
    ).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
    });
  });

  it('rejects texts with the platform renderer', async () => {
    await expect(
      createVideoPreviewPlayer(OFF, {
        renderer: 'platform',
        texts: [
          {
            text: 'Hi',
            fromUs: 0,
            toUs: 1_000_000,
            style: { fontSize: 40 },
          } as never,
        ],
      })
    ).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
    });
  });

  it('captureFrame on a platform player says to create it with the compositor', async () => {
    const p = await createVideoPreviewPlayer(OFF, { renderer: 'platform' });
    await expect(p.captureFrame()).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE,
      message: expect.stringContaining("renderer: 'compositor'"),
    });
    expect(mockNative.videoPreviewCaptureFrame).not.toHaveBeenCalled();
  });

  it('reads the platform renderer readout', async () => {
    mockNative.getVideoPreviewPlayerStatus.mockResolvedValue(
      snapshot({
        stats: {
          framesRendered: 1,
          framesDropped: 0,
          audioUnderruns: 0,
          avOffsetMs: 0,
          renderer: {
            kind: 'platform',
            requested: 'platform',
            fps: 30,
            framesPresented: 1,
            framesDropped: 0,
            decoders: [{ provider: 'x', path: 'surface' }],
            dynamicRange: 'sdr',
            dynamicRangeReason: 'platform renderer',
          },
        },
      })
    );
    const p = await createVideoPreviewPlayer(OFF);
    const s = await p.getStatus();
    expect(s.stats.renderer?.kind).toBe('platform');
    expect(s.stats.renderer?.requested).toBe('platform');
  });

  it('parses the renderer readouts', async () => {
    mockNative.getVideoPreviewPlayerStatus.mockResolvedValue(
      snapshot({
        stats: {
          framesRendered: 10,
          framesDropped: 1,
          audioUnderruns: 0,
          avOffsetMs: 2,
          renderer: {
            kind: 'compositor',
            requested: 'auto',
            fps: 30,
            framesPresented: 10,
            framesDropped: 1,
            prerollSkipped: 3,
            gpuMsPerFrame: 1.5,
            renderMsPerFrame: 4.25,
            bindMsPerFrame: 0.5,
            gpu: 'gles3 Mali-G57',
            decoders: [
              { provider: 'OMX.sprd.h264.decoder', path: 'yuv-target' },
            ],
            canvas: { width: 1920, height: 1080 },
            view: { width: 1080, height: 608 },
            fellBack: false,
            dynamicRange: 'hlg',
            dynamicRangeReason: 'HDR display',
          },
        },
      })
    );
    const p = await createVideoPreviewPlayer(OFF);
    const s = await p.getStatus();
    expect(s.stats.renderer).toEqual({
      kind: 'compositor',
      requested: 'auto',
      fps: 30,
      framesPresented: 10,
      framesDropped: 1,
      prerollSkipped: 3,
      gpuMsPerFrame: 1.5,
      renderMsPerFrame: 4.25,
      bindMsPerFrame: 0.5,
      gpu: 'gles3 Mali-G57',
      decoders: [{ provider: 'OMX.sprd.h264.decoder', path: 'yuv-target' }],
      canvas: { width: 1920, height: 1080 },
      view: { width: 1080, height: 608 },
      fellBack: false,
      dynamicRange: 'hlg',
      dynamicRangeReason: 'HDR display',
    });
    expect(p.initialStatus.stats.renderer).toBeNull();
  });

  it('captures the presented frame and its difference', async () => {
    mockNative.videoPreviewCaptureFrame.mockResolvedValue({
      imageBufferId: 'img_off_cap',
      width: 640,
      height: 360,
      sourcePtsUs: 1033333,
      sourceFrameIndex: 31,
      outputPtsUs: 200000,
      psnrDb: 62.5,
      maxError: 1,
      meanError: 0.01,
    });
    const p = await createVideoPreviewPlayer(OFF);
    const cap = await p.captureFrame({
      compareTo: { bufferId: 'img_off_still' } as never,
    });
    expect(mockNative.videoPreviewCaptureFrame).toHaveBeenCalledWith(
      'vprev_1',
      { compareTo: 'img_off_still' }
    );
    expect(cap.image.bufferId).toBe('img_off_cap');
    expect(cap.sourceFrameIndex).toBe(31);
    expect(cap.sourcePtsUs).toBe(1033333);
    expect(cap.outputPtsUs).toBe(200000);
    expect(cap.difference).toEqual({
      psnrDb: 62.5,
      maxError: 1,
      meanError: 0.01,
    });
    mockNative.videoPreviewCaptureFrame.mockResolvedValue({
      errorCode: 'VIDEO_PREVIEW_INVALID_STATE',
      message: 'captureFrame needs the compositor renderer',
    });
    await expect(p.captureFrame()).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_STATE,
    });
  });

  it('creates a branded player and plays', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    expect(p.playerId).toBe('vprev_1');
    expect(p.initialStatus.state).toBe('ready');
    await p.play();
    expect(mockNative.videoPreviewPlay).toHaveBeenCalled();
    await p.setLoop(true);
    expect(mockNative.videoPreviewSetLoop).toHaveBeenCalledWith(
      'vprev_1',
      true
    );
    await p.destroy();
    await expect(p.play()).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_DESTROYED,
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

  it('play and pause on a failed or destroyed player still reject', async () => {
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
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_DESTROYED,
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
    expect(p.initialStatus.audio.status).toBe('unavailable');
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

  it('sends startAtUs, live and volume to the native create', async () => {
    await createVideoPreviewPlayer(OFF, {
      startAtUs: 1_500_000,
      live: { startAt: 'oldest', targetLatencyMs: 500, maxLatencyMs: 1500 },
      volume: 0.25,
    });
    expect(mockNative.createVideoPreviewPlayer).toHaveBeenCalledWith(
      OFF,
      expect.objectContaining({
        startAtUs: 1_500_000,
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
        'canvasColor',
        'decodePolicy',
        'dynamicRange',
        'framing',
        'live',
        'loop',
        'muted',
        'pauseOnBackground',
        'progressIntervalMs',
        'renderer',
        'startAtUs',
        'textsJson',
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
      requestedUs: 2_500_000,
      actualUs: 2_500_000,
    });
    await expect(p.seekBy(500_000)).resolves.toEqual({
      status: 'completed',
      requestedUs: 2_500_000,
      actualUs: 2_500_000,
    });
    expect(mockNative.videoPreviewSeek).toHaveBeenCalledWith(
      'vprev_1',
      500_000,
      'exact',
      true,
      expect.any(String)
    );
    mockNative.videoPreviewStepFrame.mockResolvedValueOnce({
      status: 'completed',
      requestedUs: 2_533_333,
      actualUs: 2_533_333,
    });
    await expect(p.stepFrame(1)).resolves.toMatchObject({
      actualUs: 2_533_333,
    });
    await p.destroy();
  });

  it('passes clamped and superseded seek results through, times as numbers', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    mockNative.videoPreviewSeek.mockResolvedValueOnce({
      status: 'superseded',
      requestedUs: 1_000_000,
      actualUs: 2_000_000,
    });
    mockNative.videoPreviewSeek.mockResolvedValueOnce({
      status: 'clamped',
      requestedUs: '-500000',
      actualUs: '0',
    });
    const [first, second] = await Promise.all([
      p.seekTo(1_000_000),
      p.seekTo(-500_000),
    ]);
    expect(first).toEqual({
      status: 'superseded',
      requestedUs: 1_000_000,
      actualUs: 2_000_000,
    });
    expect(second).toEqual({
      status: 'clamped',
      requestedUs: -500_000,
      actualUs: 0,
    });
    await p.destroy();
  });

  it('a destroy during a seek rejects it without onError', async () => {
    const onError = jest.fn();
    const p = await createVideoPreviewPlayer(OFF, { onError });
    let rejectSeek: (e: unknown) => void = () => undefined;
    mockNative.videoPreviewSeek.mockImplementationOnce(
      () =>
        new Promise((_resolve, reject) => {
          rejectSeek = reject;
        })
    );
    const seek = p.seekTo(1_000_000);
    await p.destroy();
    rejectSeek(
      Object.assign(new Error('destroyed'), { code: 'VIDEO_PREVIEW_DESTROYED' })
    );
    await expect(seek).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_DESTROYED,
    });
    expect(onError).not.toHaveBeenCalled();
  });

  it('sends a fractional seek target unchanged', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    mockNative.videoPreviewSeek.mockResolvedValueOnce({
      status: 'completed',
      requestedUs: 1_533_333,
      actualUs: 1_533_333,
    });
    await expect(p.seekTo(1_533_333.5)).resolves.toEqual({
      status: 'completed',
      requestedUs: 1_533_333,
      actualUs: 1_533_333,
    });
    expect(mockNative.videoPreviewSeek).toHaveBeenCalledWith(
      'vprev_1',
      1_533_333.5,
      'exact',
      false,
      expect.any(String)
    );
    await p.destroy();
  });

  it('delivers liveEdgeResynced with the lag and the new position', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    const seen: unknown[] = [];
    const off = p.addListener('liveEdgeResynced', (e) => seen.push(e));
    rn.__emit({
      playerId: 'vprev_1',
      type: 'liveEdgeResynced',
      payload: { lagMs: 4400, newUs: 4_500_000 },
    });
    expect(seen).toEqual([
      { type: 'liveEdgeResynced', lagMs: 4400, newUs: 4_500_000 },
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
        payload: { state: 'playing', previousState: 'ready', positionUs: 0 },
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
          result: { status: 'clamped', requestedUs: -500_000, actualUs: 0 },
          mode: 'keyframe',
        }),
      })
    ).toEqual({
      type: 'seekCompleted',
      result: { status: 'clamped', requestedUs: -500_000, actualUs: 0 },
      mode: 'keyframe',
    });
    expect(
      mapNative({
        playerId: 'p',
        type: 'seekCompleted',
        payload: {
          result: {
            status: 'completed',
            requestedUs: 1_010_000,
            actualUs: 999_990,
          },
        },
      })
    ).toEqual({
      type: 'seekCompleted',
      result: {
        status: 'completed',
        requestedUs: 1_010_000,
        actualUs: 999_990,
      },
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
          positionUs: 7_966_567,
        },
      })
    ).toEqual({
      type: 'stateChanged',
      state: 'buffering',
      previousState: 'playing',
      positionUs: 7_966_567,
    });
    expect(
      mapNative({
        playerId: 'p',
        type: 'positionEvicted',
        payload: { previousUs: 0, newUs: 2_999_970 },
      })
    ).toEqual({ type: 'positionEvicted', previousUs: 0, newUs: 2_999_970 });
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
            positionUs: 1_200_000,
            seekableRange: { startUs: 0, endUs: 5_000_000 },
            nativeTimestampMs: 1,
          }),
        })
      )
    ).toMatchObject({ type: 'progress', positionUs: 1_200_000 });
  });
});

describe('videopreview canvas and video size', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    __resetVideoPreviewEventsForTests();
    mockNative.createVideoPreviewPlayer.mockResolvedValue(snapshot());
  });

  it('sends no framing without a canvas, fit or crop', async () => {
    await createVideoPreviewPlayer(OFF);
    expect(
      mockNative.createVideoPreviewPlayer.mock.calls[0][1].framing
    ).toBeUndefined();
  });

  it('sends the canvas, fit and crop as one piece', async () => {
    await createVideoPreviewPlayer(OFF, {
      canvas: {
        width: 1080,
        height: 1920,
        background: { blur: { radius: 0.03125 } },
      },
      fit: 'fit',
      crop: { zoom: 2, x: 0.25 },
    });
    expect(
      mockNative.createVideoPreviewPlayer.mock.calls[0][1].framing
    ).toEqual([1080, 1920, 1, 33.75, 2, 0.25, 0.5, 2, 1]);
  });

  it('sends a color canvas as the caller wrote it, for native parsing', async () => {
    await createVideoPreviewPlayer(OFF, {
      canvas: {
        width: 1080,
        height: 1350,
        background: { color: '#1d4ed8' },
      },
      fit: 'fit',
    });
    const opts = mockNative.createVideoPreviewPlayer.mock.calls[0][1];
    expect(opts.framing).toEqual([1080, 1350, 2, 0, 2, 0.5, 0.5, 1, 0]);
    expect(opts.canvasColor).toBe('#1d4ed8');
  });

  it('rejects a canvas with the platform renderer and an invalid canvas', async () => {
    await expect(
      createVideoPreviewPlayer(OFF, {
        renderer: 'platform',
        canvas: { width: 100, height: 100 },
      })
    ).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
    });
    await expect(
      createVideoPreviewPlayer(OFF, { canvas: { width: 0, height: 100 } })
    ).rejects.toMatchObject({
      code: VideoPreviewErrorCode.VIDEO_PREVIEW_INVALID_ARGUMENT,
    });
    expect(mockNative.createVideoPreviewPlayer).not.toHaveBeenCalled();
  });

  it('reports the size in the snapshot, to onVideoSizeChanged at once and on the event', async () => {
    mockNative.createVideoPreviewPlayer.mockResolvedValue(
      snapshot({ videoSize: { width: 1080, height: 1920 } })
    );
    const sizes: Array<{ width: number; height: number }> = [];
    const player = await createVideoPreviewPlayer(OFF, {
      onVideoSizeChanged: (s) => sizes.push(s),
    });
    expect(player.initialStatus.videoSize).toEqual({
      width: 1080,
      height: 1920,
    });
    expect(sizes).toEqual([{ width: 1080, height: 1920 }]);
    rn.__emit({
      playerId: 'vprev_1',
      type: 'videoSizeChanged',
      payload: JSON.stringify({ width: 1080, height: 1350 }),
    });
    expect(sizes).toEqual([
      { width: 1080, height: 1920 },
      { width: 1080, height: 1350 },
    ]);
  });

  it('a snapshot without a size has videoSize null and onVideoSizeChanged waits', async () => {
    const sizes: unknown[] = [];
    const player = await createVideoPreviewPlayer(OFF, {
      onVideoSizeChanged: (s) => sizes.push(s),
    });
    expect(player.initialStatus.videoSize).toBeNull();
    expect(sizes).toEqual([]);
  });

  it('maps the videoSize event', () => {
    expect(
      mapNative({
        playerId: 'p',
        type: 'videoSizeChanged',
        payload: { width: 720, height: 1280 },
      })
    ).toEqual({ type: 'videoSizeChanged', width: 720, height: 1280 });
  });
});

describe('videopreview times in microseconds', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    __resetVideoPreviewEventsForTests();
    mockNative.createVideoPreviewPlayer.mockResolvedValue(snapshot());
    mockNative.getVideoPreviewPlayerStatus.mockResolvedValue(snapshot());
  });

  it('seeks with the position as given and returns the native result', async () => {
    mockNative.videoPreviewSeek.mockResolvedValueOnce({
      status: 'completed',
      requestedUs: 2_000_000,
      actualUs: 1_999_000,
    });
    const p = await createVideoPreviewPlayer(OFF, { startAtUs: 500_000 });
    expect(mockNative.createVideoPreviewPlayer.mock.calls[0][1]).toMatchObject({
      startAtUs: 500_000,
    });
    const r = await p.seekTo(2_000_000);
    expect(mockNative.videoPreviewSeek.mock.calls[0][1]).toBe(2_000_000);
    expect(r).toEqual({
      status: 'completed',
      requestedUs: 2_000_000,
      actualUs: 1_999_000,
    });
    await p.seekBy(-250_000);
    expect(mockNative.videoPreviewSeek.mock.calls[1][1]).toBe(-250_000);
    expect(mockNative.videoPreviewSeek.mock.calls[1][3]).toBe(true);
    expect(() => p.seekTo(Number.NaN)).toThrow(VideoPreviewError);
    await p.destroy();
  });

  it('reads the status times in microseconds', async () => {
    const p = await createVideoPreviewPlayer(OFF);
    mockNative.getVideoPreviewPlayerStatus.mockResolvedValueOnce(
      snapshot({
        positionUs: 1_250_000,
        durationUs: 4_000_000,
        seekableRange: { startUs: 0, endUs: 4_000_000 },
        composition: {
          durationUs: 4_000_000,
          frames: 120,
          fps: 30,
          pieces: 1,
          overlays: 0,
          audio: 'none',
        },
      })
    );
    const s = await p.getStatus();
    expect(s.positionUs).toBe(1_250_000);
    expect(s.durationUs).toBe(4_000_000);
    expect(s.seekableRange).toEqual({ startUs: 0, endUs: 4_000_000 });
    expect(s.composition?.durationUs).toBe(4_000_000);
  });

  it('maps the timed events in microseconds', () => {
    expect(
      mapNative({
        playerId: 'p',
        type: 'seekClamped',
        payload: {
          requestedUs: 9_000_000,
          actualUs: 600_000,
          reason: 'afterLiveEdge',
        },
      })
    ).toEqual({
      type: 'seekClamped',
      requestedUs: 9_000_000,
      actualUs: 600_000,
      reason: 'afterLiveEdge',
    });
    expect(
      mapNative({
        playerId: 'p',
        type: 'positionEvicted',
        payload: { previousUs: 100_000, newUs: 2_000_000 },
      })
    ).toEqual({
      type: 'positionEvicted',
      previousUs: 100_000,
      newUs: 2_000_000,
    });
    expect(
      mapNative({
        playerId: 'p',
        type: 'liveEdgeResynced',
        payload: { lagMs: 3500, newUs: 9_000_000 },
      })
    ).toEqual({ type: 'liveEdgeResynced', lagMs: 3500, newUs: 9_000_000 });
    expect(
      mapNative({
        playerId: 'p',
        type: 'firstFrameRendered',
        payload: { positionUs: 33_333 },
      })
    ).toEqual({ type: 'firstFrameRendered', positionUs: 33_333 });
    expect(
      mapNative({
        playerId: 'p',
        type: 'audioUnavailable',
        payload: {
          reason: 'absent',
          code: 'VIDEO_NO_AUDIO_TRACK',
          atUs: 1_000_000,
        },
      })
    ).toMatchObject({ type: 'audioUnavailable', atUs: 1_000_000 });
  });
});
