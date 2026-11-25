jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releaseOfflineImageBuffer: jest.fn(),
  getOfflineImageBufferInfo: jest.fn(),
}));

jest.mock('react-native', () => {
  const mockNative = {
    exportVideo: jest.fn(),
    renderVideoFrame: jest.fn(),
    renderVideoThumbnails: jest.fn(),
    createOfflineVideoBufferFromFile: jest.fn(),
    releaseVideoBuffer: jest.fn(),
    probeVideoFileContainer: jest.fn(),
    getHdrExportSupport: jest.fn(),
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
  getHdrExportSupport,
  probeVideo,
} from '../index';
import { prepareColour } from '../colour';

const OFF = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';
const dest = { kind: 'fs' as const, path: '/tmp/out.mp4' };
const look = { kind: 'fs' as const, path: '/tmp/look.cube' };
const logLut = { kind: 'fs' as const, path: '/tmp/log.cube' };
const cam = { kind: 'fs' as const, path: '/tmp/cam.mp4' };

const rn = jest.requireMock('react-native') as {
  __mockNative: Record<string, jest.Mock>;
};
const native = rn.__mockNative as Record<string, jest.Mock>;

function lastExportOptions(): Record<string, any> {
  const calls = native.exportVideo!.mock.calls;
  return calls[calls.length - 1][3];
}

beforeEach(() => {
  for (const fn of Object.values(native)) fn.mockReset();
  native.exportVideo!.mockResolvedValue({ kind: 'fs', path: '/tmp/out.mp4' });
  native.renderVideoFrame!.mockResolvedValue({ imageBufferId: 'img_1' });
  let n = 0;
  native.createOfflineVideoBufferFromFile!.mockImplementation(async () => ({
    bufferId: `vid_off_00000000-0000-0000-0000-00000000000${++n}`,
  }));
  native.releaseVideoBuffer!.mockResolvedValue(undefined);
});

describe('colour wire (E25)', () => {
  it('sends nothing for an export without colour options', async () => {
    await exportVideo(OFF, dest, 'mp4');
    expect(lastExportOptions().composition).toBeUndefined();
  });

  it('sends dynamicRange and hdrFormat for the clip alone', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      codec: 'hevc',
      dynamicRange: 'keepHdr',
      hdrFormat: 'pq',
    });
    expect(lastExportOptions().composition).toEqual({
      sources: [],
      colour: { dynamicRange: 'keepHdr', hdrFormat: 'pq', luts: [] },
    });
  });

  it("refuses dolbyVision 'regenerate' with hdrFormat 'pq' (it writes HLG-based 8.4)", async () => {
    await expect(
      exportVideo(OFF, dest, 'mp4', {
        codec: 'hevc',
        dynamicRange: 'keepHdr',
        hdrFormat: 'pq',
        dolbyVision: 'regenerate',
      })
    ).rejects.toThrow(/regenerate' writes Dolby Vision 8.4.*'pq'/);
    expect(native.exportVideo!).not.toHaveBeenCalled();
  });

  it('refuses keepHdr without HEVC and regenerate without keepHdr', async () => {
    await expect(
      exportVideo(OFF, dest, 'mp4', { dynamicRange: 'keepHdr' })
    ).rejects.toThrow(/keepHdr' needs codec 'hevc'/);
    await expect(
      exportVideo(OFF, dest, 'mp4', { dolbyVision: 'regenerate' })
    ).rejects.toThrow(/regenerate' needs dynamicRange/);
    await expect(
      exportVideo(OFF, dest, 'mp4', { dynamicRange: 'hdr' as any })
    ).rejects.toThrow(/dynamicRange/);
  });

  it('gives every clip segment the options look, a segment its own, blanks none', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      lut: { source: look, strength: 0.5 },
      colourOverride: { curve: 'log' },
      segments: [
        { fromUs: 0, toUs: 1_000_000 },
        { blankUs: 500_000 },
        {
          fromUs: 1_000_000,
          toUs: 2_000_000,
          lut: { source: logLut, inputSpace: 'source' },
        },
        { fromUs: 2_000_000, toUs: 3_000_000, lut: null },
      ],
    });
    const c = lastExportOptions().composition;
    expect(c.colour.luts).toEqual([look, logLut]);
    expect(c.colour.pieces).toEqual([
      {
        override: { curve: 'log' },
        lut: { index: 0, strength: 0.5, inputSpace: 'rec709' },
      },
      null,
      {
        override: { curve: 'log' },
        lut: { index: 1, strength: 1, inputSpace: 'source' },
      },
      { override: { curve: 'log' } },
    ]);
  });

  it('shares one LUT file between looks and gives layers their own', async () => {
    await exportVideo(OFF, dest, 'mp4', {
      lut: { source: look },
      layers: [
        {
          source: { video: cam },
          fromUs: 0,
          toUs: 1_000_000,
          box: { cx: 0.5, cy: 0.5, w: 0.3 },
          lut: { source: look, inputSpace: 'linear' },
          colourOverride: { curve: 'hlg', primaries: 9 },
        },
      ],
    });
    const c = lastExportOptions().composition;
    expect(c.colour.luts).toEqual([look]);
    expect(c.colour.pieces).toEqual([
      { lut: { index: 0, strength: 1, inputSpace: 'rec709' } },
    ]);
    expect(c.layers[0].colour).toEqual({
      override: { curve: 'hlg', primaries: 9 },
      lut: { index: 0, strength: 1, inputSpace: 'linear' },
    });
  });

  it('checks looks and names the field', () => {
    expect(() =>
      prepareColour(
        { lut: { source: look, strength: 2 } },
        undefined,
        undefined
      )
    ).toThrow(/options.lut.strength must be 0..1/);
    expect(() =>
      prepareColour(
        { colourOverride: { curve: 'slog3' as any } },
        undefined,
        undefined
      )
    ).toThrow(/colourOverride.curve/);
    expect(() =>
      prepareColour({ colourOverride: { primaries: 3 } }, undefined, undefined)
    ).toThrow(/primaries/);
    expect(() =>
      prepareColour({ lut: { source: '/x.cube' as any } }, undefined, undefined)
    ).toThrow(/lut.source must be a FileSource/);
    expect(() =>
      prepareColour(
        { lut: { source: look, inputSpace: 'aces' as any } },
        undefined,
        undefined
      )
    ).toThrow(/inputSpace/);
  });

  it('passes the looks to a still, never the dynamic range', async () => {
    await exportVideoFrame(
      OFF,
      0,
      { kind: 'fs', path: '/tmp/a.png' },
      {
        lut: { source: look },
      }
    );
    const call = native.renderVideoFrame!.mock.calls[0];
    expect(call[2].composition.colour).toEqual({
      luts: [look],
      pieces: [{ lut: { index: 0, strength: 1, inputSpace: 'rec709' } }],
    });
  });
});

describe('probeVideo colour (E25)', () => {
  it('reads the curve, bit depth, Dolby Vision and the HDR metadata', async () => {
    native.probeVideoFileContainer!.mockResolvedValue({
      displayWidth: 640,
      displayHeight: 360,
      rotation: 0,
      codedWidth: 640,
      codedHeight: 360,
      colour: { primaries: 9, transfer: 18, matrix: 9, range: 1 },
      colourJson: JSON.stringify({
        curve: 'hlg',
        bitDepth: 10,
        dolbyVision: { profile: 8, level: 3, compatibility: 4 },
        masteringDisplay: { maxLuminance: 1000, minLuminance: 0.0001 },
        contentLight: { maxCll: 1000, maxFall: 400 },
      }),
    });
    const p = await probeVideo({ kind: 'fs', path: '/tmp/dv.mp4' });
    expect(p.colour).toEqual({
      primaries: 9,
      transfer: 18,
      matrix: 9,
      range: 1,
      curve: 'hlg',
      bitDepth: 10,
      dolbyVision: { profile: 8, level: 3, compatibility: 4 },
      masteringDisplay: { maxLuminance: 1000, minLuminance: 0.0001 },
      contentLight: { maxCll: 1000, maxFall: 400 },
    });
  });

  it('keeps the H.273 codes and names the curve without the extras', async () => {
    native.probeVideoFileContainer!.mockResolvedValue({
      displayWidth: 2,
      displayHeight: 2,
      rotation: 0,
      codedWidth: 2,
      codedHeight: 2,
      colour: { primaries: 1, transfer: 1, matrix: 1, range: 1 },
    });
    const p = await probeVideo({ kind: 'fs', path: '/tmp/a.mp4' });
    expect(p.colour).toEqual({
      primaries: 1,
      transfer: 1,
      matrix: 1,
      range: 1,
      curve: 'sdr',
      bitDepth: 8,
    });
  });
});

describe('getHdrExportSupport (E25)', () => {
  it('returns the native answer as booleans and strings', async () => {
    native.getHdrExportSupport!.mockResolvedValue({
      hlg: true,
      pq: true,
      dolbyVision: false,
      hlgEncoder: 'vt.hw',
      pqEncoder: 'vt.hw',
      reason: 'vt.hw: VideoToolbox pool, x420',
    });
    await expect(getHdrExportSupport()).resolves.toEqual({
      hlg: true,
      pq: true,
      dolbyVision: false,
      hlgEncoder: 'vt.hw',
      pqEncoder: 'vt.hw',
      reason: 'vt.hw: VideoToolbox pool, x420',
    });
  });
});
