jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releasePipelineImageBuffer: jest.fn(),
  getOfflineImageBufferInfo: jest.fn(),
}));

jest.mock('react-native', () => {
  const mockNative = {
    exportVideo: jest.fn(),
    renderVideoFrame: jest.fn(),
    renderVideoThumbnails: jest.fn(),
    createOfflineVideoBufferFromFile: jest.fn(),
    releaseVideoBuffer: jest.fn(),
    getMaxConcurrentVideoDecoders: jest.fn(),
    cancelDecode: jest.fn(),
    configureCodecs: jest.fn(),
  };
  return {
    Platform: { OS: 'ios' },
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener(): { remove: () => void } {
        return { remove: () => undefined };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
  };
});

import {
  exportVideo,
  exportVideoFrame,
  getMaxConcurrentVideoDecoders,
  getVideoDecoderBudget,
  renderVideoThumbnails,
} from '../index';
import type { ExportVideoLayer } from '../types';

const OFF = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';
const OTHER = 'vid_off_11111111-2222-3333-4444-555555555555';
const dest = { kind: 'fs' as const, path: '/tmp/out.mp4' };
const cam = { kind: 'fs' as const, path: '/tmp/cam.mp4' };
const game = { kind: 'fs' as const, path: '/tmp/game.mp4' };
const logo = { kind: 'fs' as const, path: '/tmp/logo.png' };

const rn = jest.requireMock('react-native') as {
  __mockNative: Record<string, jest.Mock>;
};
const native = rn.__mockNative as Record<string, jest.Mock>;

function lastExportOptions(): Record<string, any> {
  const calls = native.exportVideo!.mock.calls;
  return calls[calls.length - 1][3];
}

let opened = 0;

beforeEach(() => {
  for (const fn of Object.values(native)) fn.mockReset();
  opened = 0;
  native.exportVideo!.mockResolvedValue({
    outputKind: 'fs',
    outputPath: '/tmp/out.mp4',
  });
  native.createOfflineVideoBufferFromFile!.mockImplementation(async () => {
    opened += 1;
    const n = String(opened).padStart(12, '0');
    return {
      bufferId: `vid_off_00000000-0000-0000-0000-${n}`,
      kind: 'offline',
      state: 'finalized',
    };
  });
  native.releaseVideoBuffer!.mockResolvedValue(undefined);
  native.renderVideoFrame!.mockResolvedValue({ imageBufferId: 'img_1' });
});

function layer(extra: Partial<ExportVideoLayer> = {}): ExportVideoLayer {
  return {
    source: { video: cam },
    fromUs: 0,
    toUs: 1_000_000,
    box: { cx: 0.8, cy: 0.2, w: 0.3 },
    ...extra,
  };
}

describe('layers wire format', () => {
  it('sends no composition for the clip alone', async () => {
    await exportVideo(OFF, dest, 'mp4', {});
    expect(lastExportOptions().composition).toBeUndefined();
    expect(native.createOfflineVideoBufferFromFile).not.toHaveBeenCalled();
  });

  it('opens a layer file for the call, sends its box and releases it after', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      layers: [
        layer({
          shape: 'circle',
          border: { width: 0.01, color: '#ffffff' },
          volume: 0.5,
          z: 2,
        }),
      ],
    });
    const c = lastExportOptions().composition;
    expect(c.sources).toEqual([
      { video: 'vid_off_00000000-0000-0000-0000-000000000001' },
    ]);
    expect(c.layers).toEqual([
      {
        source: 1,
        fromUs: 0,
        toUs: 1_000_000,
        sourceInUs: 0,
        cx: 0.8,
        cy: 0.2,
        w: 0.3,
        rotation: 0,
        shape: 'circle',
        cornerRadius: 0,
        opacity: 1,
        z: 2,
        volume: 0.5,
        border: { width: 0.01, color: '#ffffff' },
      },
    ]);
    expect(c.pieces).toBeUndefined();
    expect(native.releaseVideoBuffer).toHaveBeenCalledWith(
      'vid_off_00000000-0000-0000-0000-000000000001'
    );
  });

  it('releases the opened files when the export fails', async () => {
    native.exportVideo!.mockRejectedValue(
      new Error('VIDEO_DECODER_BUDGET_EXCEEDED: too many')
    );
    await expect(
      exportVideo(OFF, dest, 'mp4', { layers: [layer()] })
    ).rejects.toThrow(/VIDEO_DECODER_BUDGET_EXCEEDED/);
    expect(native.releaseVideoBuffer).toHaveBeenCalledTimes(1);
  });

  it('gives every layer its own source, shares images and segment files', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      segments: [
        { fromUs: 0, toUs: 1_000_000 },
        { fromUs: 0, toUs: 2_000_000, source: { video: game } },
        { durationUs: 500_000, source: { image: logo } },
        { fromUs: 5_000_000, toUs: 6_000_000, source: { video: game } },
        { fromUs: 1_000_000, toUs: 2_000_000, source: { video: OFF } },
      ],
      layers: [
        layer(),
        layer({ fromUs: 2_000_000, toUs: 3_000_000 }),
        layer({ source: { image: logo }, opacity: 0.4 }),
        layer({ source: { video: OTHER } }),
      ],
    });
    const o = lastExportOptions();
    // A still is timed like a blank on the segment wire.
    expect(o.segments).toEqual([
      0, 1_000_000, 0, 0, 2_000_000, 0, 0, 0, 500_000, 5_000_000, 6_000_000, 0,
      1_000_000, 2_000_000, 0,
    ]);
    const c = o.composition;
    // game (shared by its two segments), logo (shared), cam twice, OTHER.
    expect(c.pieces).toEqual([0, 1, 2, 1, 0]);
    expect(c.sources).toHaveLength(5);
    expect(c.sources[1]).toEqual({ image: logo });
    expect(c.layers.map((l: { source: number }) => l.source)).toEqual([
      3, 4, 2, 5,
    ]);
    expect(c.sources[4]).toEqual({ video: OTHER });
    expect(native.createOfflineVideoBufferFromFile).toHaveBeenCalledTimes(3);
    expect(native.releaseVideoBuffer).toHaveBeenCalledTimes(3);
  });

  it('takes every form of the colour grammar for a border, and its source rectangle', async () => {
    for (const color of ['#fff', '#fff8', '#ffffff', '#ffffff80']) {
      await exportVideo(OFF, dest, 'mp4', {
        layers: [
          layer({
            border: { width: 0.01, color },
            sourceRect: { x: 0.25, y: 0, w: 0.5, h: 1 },
            z: -3,
          }),
        ],
      });
      const l = lastExportOptions().composition.layers[0];
      expect(l.border).toEqual({ width: 0.01, color });
      expect(l.sourceRect).toEqual([0.25, 0, 0.5, 1]);
      expect(l.z).toBe(-3);
    }
  });

  it('rejects the exported clip itself as a layer', async () => {
    await expect(
      exportVideo(OFF, dest, 'mp4', {
        layers: [layer({ source: { video: OFF } })],
      })
    ).rejects.toThrow(/exported clip’s own VideoBuffer/);
  });

  it.each([
    [{ box: { cx: 0.5, cy: 0.5, w: 0 } }, /box\.w/],
    [{ shape: 'oval' as never }, /shape/],
    [{ cornerRadius: 0.7 }, /cornerRadius/],
    [{ border: { width: 0.01, color: 'red' } }, /border\.color/],
    [{ sourceRect: { x: 0.5, y: 0, w: 0.6, h: 1 } }, /sourceRect/],
    [
      { border: { width: 0.01, color: '#ffffff0' } },
      /border\.color must be '#rgb'/,
    ],
    [{ z: 1.5 }, /layers\[0\]\.z must be an integer/],
    [{ z: Infinity }, /layers\[0\]\.z must be an integer/],
    [{ volume: 5 }, /volume/],
    [{ opacity: -1 }, /opacity/],
    [{ toUs: 0 }, /fromUs < toUs/],
    [
      { source: { video: cam, image: logo } as never },
      /\{ video \} or \{ image \}/,
    ],
  ])('rejects an invalid layer %#', async (extra, message) => {
    await expect(
      exportVideo(OFF, dest, 'mp4', { layers: [layer(extra)] })
    ).rejects.toThrow(message);
    expect(native.exportVideo).not.toHaveBeenCalled();
  });

  it('rejects a still without an image and a video segment with an image', async () => {
    await expect(
      exportVideo(OFF, dest, 'mp4', {
        segments: [{ durationUs: 1000, source: { video: cam } } as never],
      })
    ).rejects.toThrow(/must be \{ image \} here/);
    await expect(
      exportVideo(OFF, dest, 'mp4', {
        segments: [{ fromUs: 0, toUs: 10, source: { image: logo } } as never],
      })
    ).rejects.toThrow(/must be \{ video \} here/);
  });

  it('sends the same composition with a still and with thumbnails', async () => {
    native.renderVideoThumbnails!.mockResolvedValue({
      imageBufferId: 'img_2',
      width: 160,
      height: 90,
      frames: [],
    });
    const { getOfflineImageBufferInfo } = jest.requireMock(
      '../../imagebuffer'
    ) as { getOfflineImageBufferInfo: jest.Mock };
    getOfflineImageBufferInfo.mockResolvedValue({ bufferId: 'img_2' });
    const { exportOfflineImageBufferFrame } = jest.requireMock(
      '../../imagebuffer'
    ) as { exportOfflineImageBufferFrame: jest.Mock };
    exportOfflineImageBufferFrame.mockResolvedValue({
      kind: 'fs',
      path: '/tmp/s.jpg',
    });
    await exportVideoFrame(OFF, 500_000, dest, { layers: [layer()] });
    expect(
      native.renderVideoFrame!.mock.calls[0][2].composition.layers
    ).toHaveLength(1);
    await renderVideoThumbnails(OFF, [0], { layers: [layer()] });
    expect(
      native.renderVideoThumbnails!.mock.calls[0][2].composition.sources
    ).toHaveLength(1);
    expect(native.releaseVideoBuffer).toHaveBeenCalledTimes(2);
  });
});

describe('getMaxConcurrentVideoDecoders', () => {
  it('asks for 720p H.264 at 30 fps by default and returns the count', async () => {
    native.getMaxConcurrentVideoDecoders!.mockResolvedValue({
      max: 8,
      hardware: 6,
      software: 2,
      byMemory: 9,
      bytesPerDecoder: 19353600,
      memoryBudgetBytes: 201326592,
      limitedBy: 'hardware+software',
      capacity: { present: true, instances: 10, fps: 191, source: 'measured' },
    });
    await expect(getMaxConcurrentVideoDecoders()).resolves.toBe(8);
    expect(native.getMaxConcurrentVideoDecoders).toHaveBeenCalledWith({
      codec: 'h264',
      width: 1280,
      height: 720,
      fps: 30,
    });
    const b = await getVideoDecoderBudget({
      codec: 'hevc',
      width: 1920,
      height: 1080,
    });
    expect(b.capacity.source).toBe('measured');
    expect(b.hardware).toBe(6);
  });

  it('rejects a bad stream', async () => {
    await expect(getMaxConcurrentVideoDecoders({ width: 0 })).rejects.toThrow(
      /width/
    );
    await expect(
      getMaxConcurrentVideoDecoders({ codec: 'mpeg2' as never })
    ).rejects.toThrow(/codec/);
  });
});
