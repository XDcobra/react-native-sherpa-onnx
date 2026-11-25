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
    probeVideoFileContainer: jest.fn(),
    getExportOutputSize: jest.fn(),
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
  getExportOutputSize,
  probeVideo,
  renderVideoThumbnails,
} from '../index';

const OFF = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';
const dest = { kind: 'fs' as const, path: '/tmp/out.mp4' };

const rn = jest.requireMock('react-native') as {
  __mockNative: Record<string, jest.Mock>;
};
const native = rn.__mockNative as {
  exportVideo: jest.Mock;
  renderVideoFrame: jest.Mock;
  renderVideoThumbnails: jest.Mock;
  probeVideoFileContainer: jest.Mock;
  getExportOutputSize: jest.Mock;
};

function exportOptions(): Record<string, unknown> {
  const calls = native.exportVideo.mock.calls;
  return calls[calls.length - 1][3];
}

beforeEach(() => {
  for (const fn of Object.values(native)) fn.mockReset();
  native.exportVideo.mockResolvedValue({
    outputKind: 'fs',
    outputPath: '/tmp/out.mp4',
  });
});

describe('canvas and framing wire format', () => {
  it('sends nothing without a canvas, fit or crop', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      segments: [{ fromUs: 0, toUs: 1_000_000 }],
    });
    expect(exportOptions().framing).toBeUndefined();
  });

  it('sends the canvas, a blur background and one piece for a plain range', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      canvas: {
        width: 1080,
        height: 1920,
        background: { blur: { radius: 0.0625 } },
      },
      fit: 'fit',
    });
    // The blur is a fraction of the shorter side; the wire carries its pixels.
    expect(exportOptions().framing).toEqual([
      1080, 1920, 1, 0, 0, 0, 67.5, 2, 0.5, 0.5, 1, 0,
    ]);
  });

  it('sends a color background as sRGB', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      canvas: { width: 1080, height: 1080, background: { color: '#ff8000' } },
    });
    const f = exportOptions().framing as number[];
    expect(f.slice(0, 3)).toEqual([1080, 1080, 0]);
    expect(f[3]).toBeCloseTo(1, 6);
    expect(f[4]).toBeCloseTo(128 / 255, 6);
    expect(f[5]).toBeCloseTo(0, 6);
    expect(f[6]).toBe(0);
    // '#f80' is '#ff8800'
    await exportVideo(OFF, dest, 'mp4', {
      canvas: { width: 4, height: 4, background: { color: '#f80' } },
    });
    const g = exportOptions().framing as number[];
    expect(g[4]).toBeCloseTo(136 / 255, 6);
  });

  it('puts per-segment fit and crop in segment order, blanks as zeros', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      canvas: { width: 1080, height: 1350 },
      fit: 'fill',
      segments: [
        { fromUs: 0, toUs: 1_000_000, fit: 'fit' },
        { blankUs: 500_000 },
        {
          fromUs: 1_000_000,
          toUs: 2_000_000,
          crop: { x: 0.25, y: 0.75, zoom: 2 },
        },
      ],
    });
    expect(exportOptions().segments).toEqual([
      0, 1_000_000, 0, 0, 0, 500_000, 1_000_000, 2_000_000, 0,
    ]);
    expect(exportOptions().framing).toEqual([
      1080, 1350, 0, 0, 0, 0, 0,
      // fit, x, y, zoom, hasCrop per segment
      2, 0.5, 0.5, 1, 0, 0, 0, 0, 0, 0, 1, 0.25, 0.75, 2, 1,
    ]);
  });

  it('a crop alone is framing too (the canvas stays the clip)', async () => {
    await exportVideo(OFF, dest, 'mp4', { crop: { zoom: 1.5 } });
    expect(exportOptions().framing).toEqual([
      0, 0, 0, 0, 0, 0, 0, 0, 0.5, 0.5, 1.5, 1,
    ]);
  });

  it.each([
    [{ canvas: { width: 0, height: 100 } }, /canvas.width/],
    [{ canvas: { width: 100, height: 20000 } }, /canvas.height/],
    [{ canvas: { width: NaN, height: 100 } }, /canvas.width/],
    [
      { canvas: { width: 10, height: 10, background: { color: 'red' } } },
      /#rgb/,
    ],
    [
      {
        canvas: {
          width: 10,
          height: 10,
          background: { blur: { radius: -1 } },
        },
      },
      /radius/,
    ],
    [
      {
        canvas: {
          width: 10,
          height: 10,
          background: { blur: { radius: 0.3 } },
        },
      },
      /blur.radius must be 0..0.25 \(of the canvas's shorter side\)/,
    ],
    [
      { canvas: { width: 10, height: 10, background: { color: '#f808' } } },
      /canvas.background.color has no alpha/,
    ],
    [
      { canvas: { width: 10, height: 10, background: { color: '#ff880080' } } },
      /canvas.background.color has no alpha/,
    ],
    [
      {
        canvas: {
          width: 10,
          height: 10,
          background: { blur: { radius: 1 }, color: '#000' },
        },
      },
      /either/,
    ],
    [{ canvas: { width: 10, height: 10, background: {} } }, /either/],
    [{ fit: 'cover' }, /'fill' or 'fit'/],
    [{ crop: { zoom: 0.5 } }, /zoom/],
    [{ crop: { zoom: 40 } }, /zoom/],
    [{ crop: { x: 1.5, zoom: 2 } }, /0\.\.1/],
    [{ crop: { y: -0.1, zoom: 2 } }, /0\.\.1/],
    [
      { segments: [{ fromUs: 0, toUs: 10, fit: 'zoom' }] },
      /segments\[0\]\.fit/,
    ],
    [
      { segments: [{ fromUs: 0, toUs: 10, crop: { zoom: 99 } }] },
      /segments\[0\]\.crop/,
    ],
  ] as Array<[Record<string, unknown>, RegExp]>)(
    'rejects %j',
    async (options, message) => {
      await expect(
        exportVideo(OFF, dest, 'mp4', options as never)
      ).rejects.toThrow(message);
      expect(native.exportVideo).not.toHaveBeenCalled();
    }
  );

  it('a blank segment takes no fit or crop', async () => {
    await expect(
      exportVideo(OFF, dest, 'mp4', {
        segments: [{ blankUs: 1000, fit: 'fit' } as never],
      })
    ).rejects.toThrow(/segments\[0\]/);
  });

  it('stills and thumbnails get the same framing', async () => {
    native.renderVideoFrame.mockResolvedValue({ imageBufferId: 'img_off_x' });
    await exportVideoFrame(OFF, 0, dest, {
      canvas: { width: 1080, height: 1920 },
      fit: 'fit',
    }).catch(() => undefined);
    const stillOpts = native.renderVideoFrame.mock.calls[0][2];
    expect(stillOpts.framing).toEqual([
      1080, 1920, 0, 0, 0, 0, 0, 2, 0.5, 0.5, 1, 0,
    ]);
    native.renderVideoThumbnails.mockRejectedValue(new Error('stop'));
    await renderVideoThumbnails(OFF, [0], {
      canvas: { width: 1080, height: 1080 },
    }).catch(() => undefined);
    expect(native.renderVideoThumbnails.mock.calls[0][2].framing).toEqual([
      1080, 1080, 0, 0, 0, 0, 0, 0, 0.5, 0.5, 1, 0,
    ]);
  });
});

describe('getExportOutputSize and probeVideo', () => {
  it('asks the native size function with the canvas', async () => {
    native.getExportOutputSize.mockResolvedValue({ width: 540, height: 960 });
    const size = await getExportOutputSize(OFF, {
      maxSide: 960.9,
      canvas: { width: 1080, height: 1920 },
    });
    expect(size).toEqual({ width: 540, height: 960 });
    expect(native.getExportOutputSize).toHaveBeenCalledWith(OFF, {
      maxSide: 960,
      framing: [1080, 1920, 0, 0, 0, 0, 0, 0, 0.5, 0.5, 1, 0],
    });
    await getExportOutputSize(OFF);
    expect(native.getExportOutputSize).toHaveBeenLastCalledWith(OFF, {
      maxSide: 0,
      framing: undefined,
    });
    await expect(getExportOutputSize(OFF, { maxSide: -1 })).rejects.toThrow(
      /maxSide/
    );
  });

  it('probeVideo returns the upright size, rotation and color', async () => {
    native.probeVideoFileContainer.mockResolvedValue({
      inputFormatName: 'mov',
      codecName: 'h264',
      codedWidth: 1920,
      codedHeight: 1080,
      displayWidth: 1080,
      displayHeight: 1920,
      rotation: 90,
      color: { primaries: 1, transfer: 1, matrix: 1, range: 1 },
    });
    const p = await probeVideo({ kind: 'fs', path: '/tmp/a.mp4' });
    expect(p).toEqual({
      displayWidth: 1080,
      displayHeight: 1920,
      rotation: 90,
      // E25 added the curve and the bit depth (here named from the H.273 code).
      color: {
        primaries: 1,
        transfer: 1,
        matrix: 1,
        range: 1,
        curve: 'sdr',
        bitDepth: 8,
      },
      codedWidth: 1920,
      codedHeight: 1080,
    });
  });

  it('probeVideo rejects a native result without the display size', async () => {
    native.probeVideoFileContainer.mockResolvedValue({
      inputFormatName: 'mov',
      codecName: 'h264',
      codedWidth: 1920,
      codedHeight: 1080,
    });
    await expect(
      probeVideo({ kind: 'fs', path: '/tmp/a.mp4' })
    ).rejects.toThrow(/displayWidth/);
    await expect(probeVideo(null as never)).rejects.toThrow(/FileSource/);
  });
});
