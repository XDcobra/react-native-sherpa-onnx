jest.mock('react-native', () => {
  const mockNative = {
    startFileIngestToLiveBuffer: jest.fn(),
    cancelDecode: jest.fn(),
  };
  return {
    NativeEventEmitter: class {
      addListener(): { remove: () => void } {
        return { remove: () => {} };
      }
    },
    NativeModules: { SherpaOnnx: {} },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
  };
});

import { ingestFileToLiveAudioBuffer } from '../index';

describe('ingestFileToLiveAudioBuffer forceMono', () => {
  const liveBufferId = 'live_11111111-1111-1111-1111-111111111111';
  const source = { type: 'fs', path: '/tmp/a.wav' } as any;
  const mockNative = (
    jest.requireMock('react-native') as {
      __mockNative: { startFileIngestToLiveBuffer: jest.Mock };
    }
  ).__mockNative;

  beforeEach(() => {
    mockNative.startFileIngestToLiveBuffer.mockReset();
    mockNative.startFileIngestToLiveBuffer.mockResolvedValue({
      ingestId: 'ingest_1',
    });
  });

  it('rejects forceMono: false (live buffers are mono-only)', async () => {
    await expect(
      ingestFileToLiveAudioBuffer(liveBufferId as any, source, {
        forceMono: false as any,
      })
    ).rejects.toMatchObject({ code: 'AUDIO_INVALID_ARGUMENT' });
    expect(mockNative.startFileIngestToLiveBuffer).not.toHaveBeenCalled();
  });

  it('still starts with the default (mono downmix)', async () => {
    await ingestFileToLiveAudioBuffer(liveBufferId as any, source);
    expect(mockNative.startFileIngestToLiveBuffer).toHaveBeenCalledTimes(1);
    expect(mockNative.startFileIngestToLiveBuffer.mock.calls[0][3]).toBe(true);
  });
});
