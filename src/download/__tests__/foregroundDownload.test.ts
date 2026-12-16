import { createForegroundDownloadTask } from '../foregroundDownload';

const mockListeners: Record<string, (event: object) => void> = {};

jest.mock('react-native', () => ({
  NativeModules: { SherpaOnnx: {} },
  NativeEventEmitter: class {
    addListener(name: string, listener: (event: object) => void) {
      mockListeners[name] = listener;
    }
  },
}));
jest.mock('../../NativeSherpaOnnx', () => ({}));

function listen(id: string) {
  const done = jest.fn();
  const error = jest.fn();
  createForegroundDownloadTask({
    id,
    url: 'https://example.org/file',
    destination: '/file',
  })
    .done(done)
    .error(error);
  return { done, error };
}

it.each([0, 3, 9])(
  'rejects completion with %i of 8 bytes once',
  (bytesDownloaded) => {
    const id = 'mismatch';
    const { done, error } = listen(id);
    const complete = mockListeners.sherpaForegroundDownloadComplete!;
    complete({ id, bytesDownloaded, bytesTotal: 8 });
    complete({ id, bytesDownloaded: 8, bytesTotal: 8 });
    expect(error).toHaveBeenCalledTimes(1);
    expect(done).not.toHaveBeenCalled();
  }
);

it('uses the begin length when an empty completion omits it', () => {
  const id = 'empty';
  const { done, error } = listen(id);
  mockListeners.sherpaForegroundDownloadBegin!({ id, expectedBytes: 8 });
  mockListeners.sherpaForegroundDownloadComplete!({ id, bytesDownloaded: 0 });
  expect(error).toHaveBeenCalledTimes(1);
  expect(done).not.toHaveBeenCalled();
});

it.each([8, -1])('accepts a nonempty download with total %i', (bytesTotal) => {
  const id = 'success';
  const { done, error } = listen(id);
  mockListeners.sherpaForegroundDownloadComplete!({
    id,
    bytesDownloaded: 8,
    bytesTotal,
  });
  expect(done).toHaveBeenCalledTimes(1);
  expect(error).not.toHaveBeenCalled();
});
