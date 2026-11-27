jest.mock('../../imagebuffer', () => ({}));

jest.mock('react-native', () => ({
  Platform: { OS: 'ios' },
  NativeModules: { SherpaOnnx: {} },
  NativeEventEmitter: class {
    addListener() {
      return { remove: () => undefined };
    }
  },
  TurboModuleRegistry: { getEnforcing: () => ({}) },
}));

import { VideoBufferErrorCode } from '../index';

describe('VideoBufferErrorCode', () => {
  const values = Object.values(VideoBufferErrorCode) as string[];

  it('is exported from the module entry', () => {
    expect(VideoBufferErrorCode.BUFFER_NOT_FOUND).toBe(
      'VIDEO_BUFFER_NOT_FOUND'
    );
  });

  it('names every code after its value, without the preview codes', () => {
    for (const [key, value] of Object.entries(VideoBufferErrorCode)) {
      expect(value).toBe(`VIDEO_${key}`);
      expect(value.startsWith('VIDEO_PREVIEW_')).toBe(false);
    }
    expect(new Set(values).size).toBe(values.length);
  });
});
