jest.mock('../../videobuffer/ids', () => ({
  resolvePipelineVideoBufferId: (source: unknown) => String(source),
}));

jest.mock('../../videobuffer/exportComposition', () => {
  const actual = jest.requireActual('../../videobuffer/exportComposition');
  return {
    normalizeExportSegments: actual.normalizeExportSegments,
    flattenExportSegments: actual.flattenExportSegments,
    normalizeExportOverlays: actual.normalizeExportOverlays,
    prepareExportComposition: jest.fn(
      async (
        _main: string,
        _segments: unknown,
        layers: unknown[] | undefined
      ) => {
        const release = jest.fn(async () => undefined);
        mockPrepared.push(release);
        return {
          wire: layers?.length
            ? { sources: [{ video: 'vid_off_layer' }], layers: [{ source: 1 }] }
            : undefined,
          opened: [],
          release,
        };
      }
    ),
  };
});

const mockPrepared: jest.Mock[] = [];

jest.mock('../../imagebuffer', () => ({
  getOfflineImageBufferInfo: jest.fn(),
}));

const mockMixers: Array<{
  mixerId: string;
  updatePlan: jest.Mock;
  attachToPreview: jest.Mock;
  destroy: jest.Mock;
}> = [];
jest.mock('../../audiomix', () => ({
  createAudioMixer: jest.fn(async () => {
    const m = {
      mixerId: `mix_${mockMixers.length + 1}`,
      updatePlan: jest.fn(async () => undefined),
      attachToPreview: jest.fn(async () => ({})),
      destroy: jest.fn(async () => undefined),
    };
    mockMixers.push(m);
    return m;
  }),
}));

jest.mock('react-native', () => {
  const mockNative = {
    createVideoPreviewPlayer: jest.fn(),
    videoPreviewSetComposition: jest.fn(),
    getVideoPreviewPlayerStatus: jest.fn(),
    destroyVideoPreviewPlayer: jest.fn(async () => undefined),
  };
  return {
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener() {
        return { remove: () => undefined };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    Platform: { OS: 'android' },
    codegenNativeComponent: () => 'View',
    View: 'View',
    __mockNative: mockNative,
  };
});

import { createVideoPreviewPlayer, VideoPreviewError } from '../index';
import { encodeComposition } from '../composition';
import { __resetVideoPreviewEventsForTests } from '../events';

const rn = jest.requireMock('react-native') as {
  __mockNative: {
    createVideoPreviewPlayer: jest.Mock;
    videoPreviewSetComposition: jest.Mock;
    getVideoPreviewPlayerStatus: jest.Mock;
    destroyVideoPreviewPlayer: jest.Mock;
  };
};
const native = rn.__mockNative;

function snap(over: Record<string, unknown> = {}) {
  return {
    playerId: 'vprev_1',
    bufferId: 'vid_off_x',
    bufferKind: 'offlineVideoBuffer',
    state: 'ready',
    positionUs: 0,
    durationUs: 5000,
    seekableRange: { startUs: 0, endUs: 5000 },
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
      renderer: null,
      sync: { offsetMs: 1.5, frames: 12, frameMs: 33.3 },
    },
    composition: {
      durationUs: 1800,
      frames: 54,
      fps: 30,
      pieces: 3,
      overlays: 0,
      audio: 'track',
    },
    ...over,
  };
}

describe('encodeComposition', () => {
  it('flattens segments to [fromUs, toUs, blankUs] and keeps the track sound by default', () => {
    const c = encodeComposition({
      segments: [{ fromUs: 2_000_000, toUs: 3_000_000 }, { blankUs: 500_000 }],
    });
    expect(c.segments).toEqual([2_000_000, 3_000_000, 0, 0, 0, 500_000]);
    expect(c.audio).toBe('track');
    expect(c.overlays).toEqual([]);
  });

  it('is the whole clip without segments', () => {
    expect(encodeComposition({}).segments).toEqual([]);
  });

  it('takes the export rules for segments', () => {
    expect(() =>
      encodeComposition({ segments: [{ fromUs: 5, toUs: 5 }] })
    ).toThrow(VideoPreviewError);
    expect(() => encodeComposition({ segments: [] })).toThrow(
      VideoPreviewError
    );
    expect(() => encodeComposition({ segments: [{ blankUs: 0 }] })).toThrow(
      VideoPreviewError
    );
  });

  it('resolves the audio source', () => {
    expect(encodeComposition({ audio: { source: 'none' } }).audio).toBe('none');
    const plan = { clips: [] };
    const mixed = encodeComposition({
      audio: { mix: plan as never },
    });
    expect(mixed.audio).toBe('mix');
    expect(mixed.resolved.mix).toBe(plan);
    expect(() =>
      encodeComposition({ audio: { source: 'buffer' } as never })
    ).toThrow(VideoPreviewError);
  });
});

describe('createVideoPreviewPlayer with a composition', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    mockMixers.length = 0;
    __resetVideoPreviewEventsForTests();
    native.createVideoPreviewPlayer.mockResolvedValue(
      snap({ composition: null })
    );
    native.videoPreviewSetComposition.mockResolvedValue(snap());
  });

  it('sets it natively and returns its snapshot', async () => {
    const player = await createVideoPreviewPlayer('vid_off_x', {
      composition: {
        segments: [{ fromUs: 0, toUs: 1_000_000 }, { blankUs: 300_000 }],
      },
    });
    expect(native.videoPreviewSetComposition).toHaveBeenCalledWith('vprev_1', {
      segments: [0, 1_000_000, 0, 0, 0, 300_000],
      overlays: [],
      audio: 'track',
    });
    expect(player.initialStatus.composition?.durationUs).toBe(1800);
    expect(player.initialStatus.stats.sync?.offsetMs).toBe(1.5);
  });

  it('releases the native player when the composition is refused', async () => {
    native.videoPreviewSetComposition.mockResolvedValue({
      errorCode: 'VIDEO_PREVIEW_INVALID_ARGUMENT',
      message: 'platform cannot composite',
    });
    await expect(
      createVideoPreviewPlayer('vid_off_x', { composition: {} })
    ).rejects.toMatchObject({ code: 'VIDEO_PREVIEW_INVALID_ARGUMENT' });
    expect(native.destroyVideoPreviewPlayer).toHaveBeenCalledWith('vprev_1');
  });

  it('makes one mixer for a mix plan, updates it in place and releases it with the player', async () => {
    const plan = { clips: [{ id: 'a' }] } as never;
    const player = await createVideoPreviewPlayer('vid_off_x', {
      composition: { audio: { mix: plan } },
    });
    expect(mockMixers).toHaveLength(1);
    expect(native.videoPreviewSetComposition).toHaveBeenCalledWith(
      'vprev_1',
      expect.objectContaining({ audio: 'mix' })
    );
    expect(mockMixers[0]!.attachToPreview).toHaveBeenCalledTimes(1);
    const next = { clips: [{ id: 'b' }] } as never;
    await player.updateComposition({
      segments: [{ fromUs: 0, toUs: 500_000 }],
      audio: { mix: next },
    });
    // The sound swaps through the mixer's plan, never through a new attach.
    expect(mockMixers).toHaveLength(1);
    expect(mockMixers[0]!.updatePlan).toHaveBeenCalledWith(next);
    expect(mockMixers[0]!.attachToPreview).toHaveBeenCalledTimes(1);
    expect(native.videoPreviewSetComposition).toHaveBeenCalledTimes(2);
    await player.destroy();
    expect(mockMixers[0]!.destroy).toHaveBeenCalled();
  });

  it('updateComposition rejects a malformed composition before the native call', async () => {
    const player = await createVideoPreviewPlayer('vid_off_x', {
      composition: {},
    });
    native.videoPreviewSetComposition.mockClear();
    await expect(
      player.updateComposition({ segments: [{ fromUs: 9, toUs: 1 }] })
    ).rejects.toBeInstanceOf(VideoPreviewError);
    expect(native.videoPreviewSetComposition).not.toHaveBeenCalled();
  });
});

describe('layers in a composition preview', () => {
  beforeEach(() => {
    mockPrepared.length = 0;
    native.createVideoPreviewPlayer.mockResolvedValue(snap());
    native.videoPreviewSetComposition.mockResolvedValue(snap());
  });

  it('sends the layers and the framing, keeps the files until the next composition and the release', async () => {
    const player = await createVideoPreviewPlayer('vid_off_x', {
      canvas: {
        width: 1080,
        height: 1920,
        background: { color: '#ff8000' },
      },
      composition: {
        segments: [{ fromUs: 0, toUs: 1_000_000 }],
        layers: [
          {
            source: { video: { kind: 'fs', path: '/tmp/cam.mp4' } },
            fromUs: 0,
            toUs: 1_000_000,
            box: { cx: 0.5, cy: 0.5, w: 0.5 },
          },
        ],
      },
    });
    const wire = native.videoPreviewSetComposition.mock.calls[0][1];
    expect(wire.composition.layers).toHaveLength(1);
    // The player's canvas, one look for the one segment.
    expect(wire.framing.slice(0, 3)).toEqual([1080, 1920, 2]);
    expect(wire.framing).toHaveLength(4 + 5);
    expect(wire.canvasColor).toBe('#ff8000');
    expect(mockPrepared[0]).not.toHaveBeenCalled();
    await player.updateComposition({
      segments: [{ fromUs: 0, toUs: 500_000 }],
    });
    expect(mockPrepared[0]).toHaveBeenCalledTimes(1);
    expect(
      native.videoPreviewSetComposition.mock.calls[1][1].composition
    ).toBeUndefined();
    await player.destroy();
    expect(mockPrepared[1]).toHaveBeenCalledTimes(1);
  });

  it('releases the files when the native side refuses the composition', async () => {
    native.videoPreviewSetComposition.mockResolvedValue({
      errorCode: 'VIDEO_DECODER_BUDGET_EXCEEDED',
      message: 'too many',
    });
    await expect(
      createVideoPreviewPlayer('vid_off_x', {
        composition: {
          layers: [
            {
              source: { image: { kind: 'fs', path: '/tmp/a.png' } },
              fromUs: 0,
              toUs: 10,
              box: { cx: 0.5, cy: 0.5, w: 0.2 },
            },
          ],
        },
      })
    ).rejects.toMatchObject({ code: 'VIDEO_DECODER_BUDGET_EXCEEDED' });
    expect(mockPrepared[0]).toHaveBeenCalledTimes(1);
  });

  it('keeps the documented codes: budget and gpu from native, bad looks as bad arguments', async () => {
    native.videoPreviewSetComposition.mockResolvedValueOnce(snap());
    const player = await createVideoPreviewPlayer('vid_off_x', {
      composition: {},
    });
    native.videoPreviewSetComposition.mockResolvedValueOnce({
      errorCode: 'VIDEO_GPU_UNAVAILABLE',
      message: 'no GPU',
    });
    await expect(player.updateComposition({})).rejects.toMatchObject({
      code: 'VIDEO_GPU_UNAVAILABLE',
    });
    await expect(
      player.updateComposition({
        lut: { source: { kind: 'fs', path: '/tmp/a.cube' }, strength: 2 },
      } as never)
    ).rejects.toMatchObject({ code: 'VIDEO_PREVIEW_INVALID_ARGUMENT' });
  });

  it('a mix plan the mixer refuses releases the files the composition opened', async () => {
    native.videoPreviewSetComposition.mockResolvedValue(snap());
    const audiomix = jest.requireMock('../../audiomix') as {
      createAudioMixer: jest.Mock;
    };
    audiomix.createAudioMixer.mockRejectedValueOnce(
      Object.assign(new Error('AUDIO_MIX_INVALID_PLAN: bad clip'), {
        code: 'AUDIO_MIX_INVALID_PLAN',
      })
    );
    await expect(
      createVideoPreviewPlayer('vid_off_x', {
        composition: {
          layers: [
            {
              source: { image: { kind: 'fs', path: '/tmp/a.png' } },
              fromUs: 0,
              toUs: 10,
              box: { cx: 0.5, cy: 0.5, w: 0.2 },
            },
          ],
          audio: { mix: { clips: [{ id: 'a' }] } as never },
        },
      })
    ).rejects.toMatchObject({ code: 'VIDEO_PREVIEW_INVALID_ARGUMENT' });
    expect(mockPrepared[0]).toHaveBeenCalledTimes(1);
  });

  it('a composition native refuses leaves the owned mixer on its old plan', async () => {
    native.videoPreviewSetComposition.mockResolvedValueOnce(snap());
    const before = mockMixers.length;
    const player = await createVideoPreviewPlayer('vid_off_x', {
      composition: { audio: { mix: { clips: [{ id: 'a' }] } as never } },
    });
    const mixer = mockMixers[before]!;
    native.videoPreviewSetComposition.mockResolvedValueOnce({
      errorCode: 'VIDEO_DECODER_BUDGET_EXCEEDED',
      message: 'too many',
    });
    await expect(
      player.updateComposition({
        audio: { mix: { clips: [{ id: 'b' }] } as never },
      })
    ).rejects.toMatchObject({ code: 'VIDEO_DECODER_BUDGET_EXCEEDED' });
    expect(mixer.updatePlan).not.toHaveBeenCalled();
  });
});
