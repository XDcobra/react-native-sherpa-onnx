jest.mock('react-native', () => ({
  NativeEventEmitter: class {
    addListener(): { remove: () => void } {
      return { remove: () => {} };
    }
  },
  TurboModuleRegistry: {
    getEnforcing: () => ({ installJSI: () => true }),
  },
}));

import { getOfflineAudioBufferSamplesSlice } from '../index';

// A stereo buffer in the JSI of the device: `startFrame` / `frameCount` count
// frames (L/R pairs), the result holds `frameCount * channels` floats.
const CHANNELS = 2;
const TOTAL_FRAMES = 100;
const stereo = new Float32Array(TOTAL_FRAMES * CHANNELS);
for (let f = 0; f < TOTAL_FRAMES; f++) {
  stereo[f * CHANNELS] = f; // left
  stereo[f * CHANNELS + 1] = f + 0.5; // right
}

function fakeGetOfflineBufferSamples(
  _id: string,
  startFrame: number,
  frameCount: number
): ArrayBuffer {
  const first = Math.min(startFrame, TOTAL_FRAMES);
  const frames = Math.max(0, Math.min(frameCount, TOTAL_FRAMES - first));
  return stereo.slice(first * CHANNELS, (first + frames) * CHANNELS).buffer;
}

describe('getOfflineAudioBufferSamplesSlice with a stereo buffer', () => {
  const id = 'off_22222222-2222-2222-2222-222222222222';
  const getOfflineBufferSamples = jest.fn(fakeGetOfflineBufferSamples);

  beforeEach(() => {
    getOfflineBufferSamples.mockClear();
    (globalThis as { __SherpaOnnxJSI?: unknown }).__SherpaOnnxJSI = {
      getOfflineBufferSamples,
    };
  });

  afterEach(() => {
    delete (globalThis as { __SherpaOnnxJSI?: unknown }).__SherpaOnnxJSI;
  });

  it('passes the range to JSI in frames and returns frames x channels floats', () => {
    const out = getOfflineAudioBufferSamplesSlice(id, 10, 5);
    expect(getOfflineBufferSamples).toHaveBeenCalledWith(id, 10, 5);
    expect(out).toBeInstanceOf(Float32Array);
    expect(Array.from(out)).toEqual([
      10, 10.5, 11, 11.5, 12, 12.5, 13, 13.5, 14, 14.5,
    ]);
  });

  it('is shorter near the end and empty past it', () => {
    expect(getOfflineAudioBufferSamplesSlice(id, 98, 10)).toHaveLength(4);
    expect(getOfflineAudioBufferSamplesSlice(id, 100, 10)).toHaveLength(0);
  });
});
