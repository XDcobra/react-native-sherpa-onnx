jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releasePipelineImageBuffer: jest.fn(),
  getOfflineImageBufferInfo: jest.fn(),
}));

jest.mock('react-native', () => {
  const mockNative = {
    renderVideoFrame: jest.fn(),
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

import { exportVideo, exportVideoFrame, renderVideoThumbnails } from '../index';

const OFF = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';
const rn = jest.requireMock('react-native') as {
  __mockNative: {
    renderVideoFrame: jest.Mock;
    renderVideoThumbnails: jest.Mock;
  };
};
const dest = { kind: 'fs', path: '/tmp/out.jpg' } as never;

beforeEach(() => {
  rn.__mockNative.renderVideoFrame.mockReset();
  rn.__mockNative.renderVideoThumbnails.mockReset();
});

describe('stills and thumbnails validate like an export', () => {
  const badSides = [-1, Number.NaN, Number.POSITIVE_INFINITY];

  it.each(badSides)('exportVideoFrame rejects maxSide %p', async (maxSide) => {
    await expect(exportVideoFrame(OFF, 0, dest, { maxSide })).rejects.toThrow(
      /VIDEO_INVALID_ARGUMENT: maxSide/
    );
    expect(rn.__mockNative.renderVideoFrame).not.toHaveBeenCalled();
  });

  it.each(badSides)(
    'renderVideoThumbnails rejects maxSide %p',
    async (maxSide) => {
      await expect(
        renderVideoThumbnails(OFF, [0], { maxSide })
      ).rejects.toThrow(/VIDEO_INVALID_ARGUMENT: maxSide/);
      expect(rn.__mockNative.renderVideoThumbnails).not.toHaveBeenCalled();
    }
  );

  it.each([
    [{ fromUs: -5 }, /fromUs/],
    [{ toUs: Number.NaN }, /toUs/],
    [
      { fromUs: 2_000_000, toUs: 1_000_000 },
      /toUs must be greater than fromUs/,
    ],
  ])('both reject the range %p like exportVideo', async (range, message) => {
    await expect(exportVideoFrame(OFF, 0, dest, range)).rejects.toThrow(
      message
    );
    await expect(renderVideoThumbnails(OFF, [0], range)).rejects.toThrow(
      message
    );
    await expect(exportVideo(OFF, dest, 'mp4', range)).rejects.toThrow(message);
    expect(rn.__mockNative.renderVideoFrame).not.toHaveBeenCalled();
    expect(rn.__mockNative.renderVideoThumbnails).not.toHaveBeenCalled();
  });
});
