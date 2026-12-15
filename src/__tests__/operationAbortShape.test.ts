/**
 * A native operation that takes a `signal` rejects an already aborted one with the shared
 * `AbortError` (`name: 'AbortError'`, the module's cancelled code) before any native call (decode,
 * copy and save here; the other modules assert it in their own cancel tests).
 */
jest.mock('react-native', () => {
  const native: Record<string, jest.Mock> = new Proxy(
    {},
    {
      get(target: Record<string, jest.Mock>, prop: string) {
        if (!(prop in target)) target[prop] = jest.fn();
        return target[prop];
      },
    }
  );
  return {
    NativeEventEmitter: class {
      addListener(): { remove: () => void } {
        return { remove: () => {} };
      }
    },
    NativeModules: { SherpaOnnx: {} },
    Platform: { OS: 'android' },
    TurboModuleRegistry: { getEnforcing: () => native },
    __mockNative: native,
  };
});

jest.mock('../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: (jest.requireMock('react-native') as { __mockNative: unknown })
    .__mockNative,
}));

const mockNative = (
  jest.requireMock('react-native') as {
    __mockNative: Record<string, jest.Mock>;
  }
).__mockNative;

import { createOfflineAudioBufferFromFile } from '../audiobuffer';
import { copyFile } from '../fileio';
import { saveAudioAsFile } from '../audio';

const aborted = () => {
  const controller = new AbortController();
  controller.abort();
  return controller.signal;
};

const FILE = { kind: 'fs', path: '/tmp/a.wav' } as const;
const OUT = { kind: 'fs', path: '/tmp/out.wav' } as const;

describe('already aborted signal', () => {
  it('decode rejects with DECODE_CANCELLED as an AbortError', async () => {
    await expect(
      createOfflineAudioBufferFromFile(FILE, { signal: aborted() })
    ).rejects.toMatchObject({ name: 'AbortError', code: 'DECODE_CANCELLED' });
    expect(mockNative.decodeFileToOfflineBuffer).not.toHaveBeenCalled();
  });

  it('copyFile rejects with FILEIO_CANCELLED as an AbortError', async () => {
    await expect(
      copyFile(FILE, OUT, { signal: aborted() })
    ).rejects.toMatchObject({ name: 'AbortError', code: 'FILEIO_CANCELLED' });
    expect(mockNative.copyFile).not.toHaveBeenCalled();
  });

  it('saveAudioAsFile rejects with AUDIO_SAVE_CANCELLED as an AbortError', async () => {
    await expect(
      saveAudioAsFile(FILE as never, OUT, 'wav', { signal: aborted() })
    ).rejects.toMatchObject({
      name: 'AbortError',
      code: 'AUDIO_SAVE_CANCELLED',
    });
  });
});
