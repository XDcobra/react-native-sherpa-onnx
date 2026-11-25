/**
 * Buffer capacities cross the bridge in ms (policy, no seconds).
 */
jest.mock('../../imagebuffer', () => ({}));

jest.mock('react-native', () => {
  const mockNative = {
    createEmptyLiveAudioBuffer: jest.fn(),
    createEmptyLiveVideoBuffer: jest.fn(),
  };
  return {
    NativeEventEmitter: class {
      addListener(): { remove: () => void } {
        return { remove: () => {} };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    Platform: { OS: 'android' },
    __mockNative: mockNative,
  };
});

import { createEmptyLiveAudioBuffer } from '../index';
import { createEmptyLiveVideoBuffer } from '../../videobuffer';

const native = (
  jest.requireMock('react-native') as {
    __mockNative: Record<string, jest.Mock>;
  }
).__mockNative;

const liveInfo = {
  bufferId: 'live_11111111-1111-1111-1111-111111111111',
  kind: 'livePcmBuffer',
  state: 'recording',
  sampleRate: 16000,
  channelCount: 1,
  numSamples: 0,
  durationUs: 0,
  totalSamplesWritten: 0,
  ringEvictedSamples: 0,
  hasActiveSpool: true,
};

describe('live audio capacities in ms', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    native.createEmptyLiveAudioBuffer!.mockResolvedValue(liveInfo);
  });

  it('sends ringMs and a maxDuration retention in ms', async () => {
    await createEmptyLiveAudioBuffer({
      ringMs: 12_500,
      retention: { mode: 'maxDuration', maxMs: 90_000 },
    });
    const opts = native.createEmptyLiveAudioBuffer!.mock.calls[0][0];
    expect(opts).toMatchObject({
      ringMs: 12_500,
      retentionMode: 'maxDuration',
      retentionMs: 90_000,
    });
    expect(Object.keys(opts).join(',')).not.toMatch(/Seconds/);
  });

  it('sends a path trim as maxDuration with retentionTrimMaxMs', async () => {
    await createEmptyLiveAudioBuffer({
      retention: { mode: 'path', path: '/tmp/a.wav', trim: { maxMs: 30_000 } },
    });
    const opts = native.createEmptyLiveAudioBuffer!.mock.calls[0][0];
    expect(opts).toMatchObject({
      retentionMode: 'path',
      retentionTrim: 'maxDuration',
      retentionTrimMaxMs: 30_000,
    });
    expect(Object.keys(opts).join(',')).not.toMatch(/Seconds/);
  });
});

describe('live video ring in ms', () => {
  it('sends ringMs (default 10 000)', async () => {
    native.createEmptyLiveVideoBuffer!.mockResolvedValue({
      bufferId: 'lvid_11111111-1111-1111-1111-111111111111',
      kind: 'liveVideoBuffer',
      state: 'recording',
      frameCount: 0,
    });
    await createEmptyLiveVideoBuffer({ ringMs: 2500 });
    await createEmptyLiveVideoBuffer();
    expect(native.createEmptyLiveVideoBuffer!.mock.calls[0][0]).toMatchObject({
      ringMs: 2500,
    });
    expect(native.createEmptyLiveVideoBuffer!.mock.calls[1][0]).toMatchObject({
      ringMs: 10_000,
    });
    expect(
      Object.keys(native.createEmptyLiveVideoBuffer!.mock.calls[0][0]).join(',')
    ).not.toMatch(/Seconds/);
  });
});
