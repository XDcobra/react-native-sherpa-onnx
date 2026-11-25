jest.mock('../../videobuffer', () => ({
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
    videoPreviewCaptureFrame: jest.Mock;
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

  it('parses the renderer readouts', async () => {
    mockNative.videoPreviewSnapshot.mockResolvedValue(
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
    const s = await p.getSnapshot();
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
    expect(p.initialSnapshot.stats.renderer).toBeNull();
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
    expect(cap.sourcePtsMs).toBeCloseTo(1033.333, 2);
    expect(cap.outputPtsMs).toBe(200);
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
    expect(p.initialSnapshot.state).toBe('ready');
    await p.play();
    expect(mockNative.videoPreviewPlay).toHaveBeenCalled();
    await p.setLoop(true);
    expect(mockNative.videoPreviewSetLoop).toHaveBeenCalledWith(
      'vprev_1',
      true
    );
    await p.release();
    await expect(p.play()).rejects.toMatchObject({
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
    await p.release();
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
    await p.release();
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

describe('videopreview canvas and video size (E23)', () => {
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

  it('rejects a canvas with the legacy renderer and an invalid canvas', async () => {
    await expect(
      createVideoPreviewPlayer(OFF, {
        renderer: 'legacy',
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

  it('reports the size in the snapshot, to onVideoSize at once and on the event', async () => {
    mockNative.createVideoPreviewPlayer.mockResolvedValue(
      snapshot({ videoSize: { width: 1080, height: 1920 } })
    );
    const sizes: Array<{ width: number; height: number }> = [];
    const player = await createVideoPreviewPlayer(OFF, {
      onVideoSize: (s) => sizes.push(s),
    });
    expect(player.initialSnapshot.videoSize).toEqual({
      width: 1080,
      height: 1920,
    });
    expect(sizes).toEqual([{ width: 1080, height: 1920 }]);
    rn.__emit({
      playerId: 'vprev_1',
      type: 'videoSize',
      payload: JSON.stringify({ width: 1080, height: 1350 }),
    });
    expect(sizes).toEqual([
      { width: 1080, height: 1920 },
      { width: 1080, height: 1350 },
    ]);
  });

  it('a snapshot without a size has videoSize null and onVideoSize waits', async () => {
    const sizes: unknown[] = [];
    const player = await createVideoPreviewPlayer(OFF, {
      onVideoSize: (s) => sizes.push(s),
    });
    expect(player.initialSnapshot.videoSize).toBeNull();
    expect(sizes).toEqual([]);
  });

  it('maps the videoSize event', () => {
    expect(
      mapNative({
        playerId: 'p',
        type: 'videoSize',
        payload: { width: 720, height: 1280 },
      })
    ).toEqual({ type: 'videoSize', width: 720, height: 1280 });
  });
});
