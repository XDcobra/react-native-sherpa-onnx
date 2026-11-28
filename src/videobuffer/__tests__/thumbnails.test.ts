jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releasePipelineImageBuffer: jest.fn(),
  getOfflineImageBufferInfo: jest.fn(async (id: string) => ({
    bufferId: id,
    kind: 'offlineImageBuffer',
    state: 'immutable',
    frameCount: 3,
    totalBytes: 100,
    storageKind: 'ram',
  })),
}));

jest.mock('react-native', () => {
  const mockNative = {
    renderVideoThumbnails: jest.fn(),
    configureCodecs: jest.fn(),
  };
  return {
    Platform: { OS: 'android' },
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener() {
        return { remove: () => {} };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
  };
});

import { renderVideoThumbnails } from '../index';

const OFF = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';
const rn = jest.requireMock('react-native') as {
  __mockNative: { renderVideoThumbnails: jest.Mock };
};

beforeEach(() => {
  rn.__mockNative.renderVideoThumbnails.mockReset();
  rn.__mockNative.renderVideoThumbnails.mockResolvedValue({
    imageBufferId: 'img_off_th',
    width: 160,
    height: 90,
    renderer: 'gles3 Mali-G57',
    decodePath: 'yuv-target',
    renderMs: 120,
    frames: [
      { outPtsUs: 0, sourceFrameIndex: 0, sourcePtsUs: 0 },
      { outPtsUs: 500000, sourceFrameIndex: -1, sourcePtsUs: -1 },
      { outPtsUs: 1000000, sourceFrameIndex: 30, sourcePtsUs: 1000000 },
    ],
  });
});

describe('renderVideoThumbnails', () => {
  it('sends the times and composition and maps the frames', async () => {
    const r = await renderVideoThumbnails(OFF, [10, 500000.7, 1000000], {
      maxSide: 160,
      segments: [{ fromUs: 0, toUs: 400000 }, { blankUs: 200000 }],
    });
    const call = rn.__mockNative.renderVideoThumbnails.mock.calls[0];
    expect(call[0]).toBe(OFF);
    expect(call[1]).toEqual([10, 500000, 1000000]);
    expect(call[2]).toMatchObject({
      maxSide: 160,
      segments: [0, 400000, 0, 0, 0, 200000],
    });
    expect(r.image.bufferId).toBe('img_off_th');
    expect(r.width).toBe(160);
    expect(r.frames[1]).toEqual({
      timeUs: 500000.7,
      outPtsUs: 500000,
      sourceFrameIndex: -1,
      sourcePtsUs: -1,
    });
    expect(r.decodePath).toBe('yuv-target');
    expect(r.renderMs).toBe(120);
  });

  it('defaults to small thumbnails', async () => {
    await renderVideoThumbnails(OFF, [0]);
    expect(
      rn.__mockNative.renderVideoThumbnails.mock.calls[0][2]
    ).toMatchObject({
      maxSide: 160,
    });
  });

  it('rejects empty or invalid times and mixed ranges', async () => {
    await expect(renderVideoThumbnails(OFF, [])).rejects.toThrow(
      'VIDEO_INVALID_ARGUMENT'
    );
    await expect(renderVideoThumbnails(OFF, [Number.NaN])).rejects.toThrow(
      'VIDEO_INVALID_ARGUMENT'
    );
    await expect(
      renderVideoThumbnails(OFF, [0], {
        segments: [{ fromUs: 0, toUs: 100 }],
        fromUs: 0,
      })
    ).rejects.toThrow('VIDEO_INVALID_ARGUMENT');
    expect(rn.__mockNative.renderVideoThumbnails).not.toHaveBeenCalled();
  });
});
