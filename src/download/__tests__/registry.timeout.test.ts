jest.mock('@dr.pogodin/react-native-fs', () => ({
  DocumentDirectoryPath: '/mock/docs',
  mkdir: jest.fn(async () => {}),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    readText: jest.fn(async () => {
      throw Object.assign(new Error('not found'), { code: 'FILEIO_NOT_FOUND' });
    }),
    saveText: jest.fn(async (_t: string, d: { path: string }) => ({
      outputKind: 'fs',
      outputPath: d.path,
    })),
  },
}));

jest.mock('../../detect', () => ({
  detectModelsBatch: jest.fn(async () => []),
  detectModelResultMatchesCategory: jest.fn(() => true),
}));

import { refreshModels } from '../registry';
import { ModelCategory } from '../types';
import { DEFAULT_REQUEST_TIMEOUT_MS } from '../sources/fetch';

describe('refreshModels - request timeout', () => {
  const originalFetch = global.fetch;
  beforeEach(() => jest.useFakeTimers());
  afterEach(() => {
    jest.useRealTimers();
    global.fetch = originalFetch;
  });

  it('fails with a download error instead of hanging when the network never answers', async () => {
    global.fetch = jest.fn(
      () => new Promise<Response>(() => {})
    ) as unknown as typeof fetch;
    const p = refreshModels(ModelCategory.Stt, {
      source: 'github_k2_fsa',
      forceRefresh: true,
    });
    const assertion = expect(p).rejects.toMatchObject({
      code: expect.stringMatching(/^DOWNLOAD_/),
    });
    await jest.advanceTimersByTimeAsync(DEFAULT_REQUEST_TIMEOUT_MS * 3);
    await assertion;
  });
});
