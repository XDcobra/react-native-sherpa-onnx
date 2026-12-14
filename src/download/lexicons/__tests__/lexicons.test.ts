type Entry = { size: number; content: string };
var mockFs = new Map<string, Entry>();
var mockFiles = new Map<string, string>();
var mockTaskPlans: Array<(t: MockTask) => void> = [];
var mockTasks: MockTask[] = [];
var mockSpace = jest.fn(async (_b: number) => ({
  success: true as boolean,
  message: '',
}));
var mockChecksum = jest.fn(async (_p: string, _s: string) => ({
  success: true as boolean,
  error: undefined as undefined | 'DOWNLOAD_CHECKSUM_MISMATCH',
}));
var mockFetch = jest.fn();

class MockTask {
  h: Record<string, (e?: any) => void> = {};
  constructor(
    public id: string,
    public url: string,
    public destination: string
  ) {}
  progress(cb: any) {
    this.h.progress = cb;
    return this;
  }
  done(cb: any) {
    this.h.done = cb;
    return this;
  }
  error(cb: any) {
    this.h.error = cb;
    return this;
  }
  start() {
    (mockTaskPlans.shift() ?? complete(3))(this);
  }
  stop() {}
}
function complete(bytes: number) {
  return (t: MockTask) => {
    mockFs.set(t.destination, { size: bytes, content: 'x'.repeat(bytes) });
    t.h.progress?.({ bytesDownloaded: bytes, bytesTotal: bytes });
    t.h.done?.();
  };
}

jest.mock('@dr.pogodin/react-native-fs', () => ({
  __esModule: true,
  DocumentDirectoryPath: '/docs',
  exists: jest.fn(async (p: string) => mockFs.has(p)),
  mkdir: jest.fn(async () => {}),
  stat: jest.fn(async (p: string) => ({ size: mockFs.get(p)!.size })),
  moveFile: jest.fn(async (a: string, b: string) => {
    mockFs.set(b, mockFs.get(a)!);
    mockFs.delete(a);
  }),
  readDir: jest.fn(async (dir: string) => {
    const out = [...mockFs.entries()]
      .filter(([p]) => p.startsWith(`${dir}/`))
      .map(([p, e]) => ({
        name: p.slice(dir.length + 1),
        path: p,
        size: e.size,
        isFile: () => true,
      }));
    if (out.length === 0) throw new Error('ENOENT');
    return out;
  }),
}));
jest.mock('../../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    readText: jest.fn(async (src: { path: string }) => {
      const text = mockFiles.get(src.path);
      if (text === undefined) {
        throw Object.assign(new Error('nf'), { code: 'FILEIO_NOT_FOUND' });
      }
      return text;
    }),
    saveText: jest.fn(async (text: string, dest: { path: string }) => {
      mockFiles.set(dest.path, text);
      return { outputKind: 'fs', outputPath: dest.path };
    }),
    removeFileTree: jest.fn(async (p: string) => {
      mockFs.delete(p);
    }),
  },
}));
jest.mock('../../foregroundDownload', () => ({
  __esModule: true,
  cancelForegroundDownload: jest.fn(async () => {}),
  createForegroundDownloadTask: jest.fn(
    (a: { id: string; url: string; destination: string }) => {
      const t = new MockTask(a.id, a.url, a.destination);
      mockTasks.push(t);
      return t;
    }
  ),
}));
jest.mock('../../validation', () => ({
  __esModule: true,
  checkDiskSpace: (b: number) => mockSpace(b),
  validateChecksum: (p: string, s: string) => mockChecksum(p, s),
}));
jest.mock('../../sources/fetch', () => ({
  __esModule: true,
  sourceFetch: (...args: unknown[]) => mockFetch(...args),
}));

import {
  deleteLexicon,
  downloadLexicon,
  getLexiconPath,
  getLexiconsCacheStatus,
  listDownloadedLexicons,
  listLexicons,
  parseLexiconFileName,
  refreshLexicons,
} from '..';
import { clearLexiconMemoryCache } from '../lexiconCatalog';
import { buildSourceLexiconsFromGithubReleaseAssets } from '../../sources/github-common';
import { githubXdcobraProvider } from '../../sources/builtin/github-xdcobra';

const BASE =
  'https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models';
const ASSETS = [
  { name: 'lexicon-en-us.txt', size: 6, digest: `sha256:${'AA'.repeat(32)}` },
  { name: 'lexicon-vi.txt', size: 3, digest: `sha256:${'bb'.repeat(32)}` },
  { name: 'lexicon-zh-g2pw.txt', size: 9 },
  { name: 'vits-piper-vi_VN-x.tar.bz2', size: 1000 },
  { name: 'lexicon.txt', size: 1 },
].map((a) => ({ ...a, browser_download_url: `${BASE}/${a.name}` }));

const DIR = '/docs/sherpa-onnx/lexicons/sources/github_k2_fsa';

function serveAssets(assets = ASSETS) {
  mockFetch.mockImplementation(async () => ({
    response: { json: async () => ({ assets }) },
  }));
}

beforeEach(() => {
  mockFs = new Map();
  mockFiles = new Map();
  mockTaskPlans = [];
  mockTasks = [];
  clearLexiconMemoryCache();
  mockSpace.mockClear();
  mockChecksum.mockClear();
  mockFetch.mockReset();
  serveAssets();
});

describe('parseLexiconFileName', () => {
  it('parses the id, language and region', () => {
    expect(parseLexiconFileName('lexicon-en-us.txt')).toEqual({
      languageId: 'en-us',
      language: 'en',
      region: 'US',
    });
    expect(parseLexiconFileName('lexicon-vi.txt')).toEqual({
      languageId: 'vi',
      language: 'vi',
    });
    expect(parseLexiconFileName('lexicon-zh-g2pw.txt')).toEqual({
      languageId: 'zh-g2pw',
    });
  });

  it('rejects other names and paths', () => {
    expect(parseLexiconFileName('lexicon.txt')).toBeNull();
    expect(parseLexiconFileName('tokens.txt')).toBeNull();
    expect(parseLexiconFileName('../lexicon-vi.txt')).toBeNull();
  });
});

describe('lexicon catalog', () => {
  it('keeps only lexicon-<id>.txt assets of the release', () => {
    expect(
      buildSourceLexiconsFromGithubReleaseAssets(ASSETS).map((l) => l.fileName)
    ).toEqual(['lexicon-en-us.txt', 'lexicon-vi.txt', 'lexicon-zh-g2pw.txt']);
  });

  it('lists name, language id, size, checksum and url, and caches them', async () => {
    expect(await listLexicons()).toEqual([]);
    const fresh = await refreshLexicons();
    expect(fresh).toEqual([
      {
        fileName: 'lexicon-en-us.txt',
        sourceId: 'github_k2_fsa',
        languageId: 'en-us',
        language: 'en',
        region: 'US',
        url: `${BASE}/lexicon-en-us.txt`,
        bytes: 6,
        sha256: 'aa'.repeat(32),
      },
      expect.objectContaining({ fileName: 'lexicon-vi.txt', language: 'vi' }),
      expect.objectContaining({
        fileName: 'lexicon-zh-g2pw.txt',
        languageId: 'zh-g2pw',
        bytes: 9,
      }),
    ]);
    expect(await listLexicons()).toEqual(fresh);
    clearLexiconMemoryCache();
    expect(await listLexicons()).toEqual(fresh);
    expect((await getLexiconsCacheStatus()).lastUpdated).not.toBeNull();
  });

  it('uses the fresh cache and fetches again with forceRefresh', async () => {
    await refreshLexicons();
    await refreshLexicons();
    expect(mockFetch).toHaveBeenCalledTimes(1);
    await refreshLexicons({ forceRefresh: true });
    expect(mockFetch).toHaveBeenCalledTimes(2);
  });

  it('rejects a source that publishes no lexicons', async () => {
    expect(githubXdcobraProvider.listLexicons).toBeUndefined();
    await expect(
      refreshLexicons({ source: 'github_xdcobra' })
    ).rejects.toMatchObject({ code: 'DOWNLOAD_SOURCE_LIST_FAILED' });
  });
});

describe('downloadLexicon', () => {
  it('downloads into the shared directory with progress and no leftovers', async () => {
    const progress: number[] = [];
    mockTaskPlans.push(complete(3));
    const result = await downloadLexicon('lexicon-vi.txt', {
      onProgress: (p) => progress.push(p.percent),
    });
    expect(result).toEqual({
      fileName: 'lexicon-vi.txt',
      path: `${DIR}/lexicon-vi.txt`,
      downloaded: true,
    });
    expect(mockTasks[0]!.url).toBe(`${BASE}/lexicon-vi.txt`);
    expect(mockFs.has(`${DIR}/lexicon-vi.txt`)).toBe(true);
    expect(mockFs.has(`${DIR}/lexicon-vi.txt.part`)).toBe(false);
    expect(mockSpace).toHaveBeenCalledWith(3);
    expect(mockChecksum).toHaveBeenCalledWith(
      `${DIR}/lexicon-vi.txt.part`,
      'bb'.repeat(32)
    );
    expect(progress[progress.length - 1]).toBe(100);
  });

  it('does not download again when the file is there, unless overwrite', async () => {
    await downloadLexicon('lexicon-vi.txt');
    expect(await downloadLexicon('lexicon-vi.txt')).toMatchObject({
      downloaded: false,
    });
    expect(mockTasks).toHaveLength(1);
    await downloadLexicon('lexicon-vi.txt', { overwrite: true });
    expect(mockTasks).toHaveLength(2);
  });

  it('fails for an asset the source does not publish', async () => {
    await expect(downloadLexicon('lexicon-xx.txt')).rejects.toMatchObject({
      code: 'DOWNLOAD_LEXICON_NOT_FOUND',
    });
    await expect(downloadLexicon('../evil.txt')).rejects.toMatchObject({
      code: 'DOWNLOAD_LEXICON_NOT_FOUND',
    });
    expect(mockTasks).toHaveLength(0);
  });

  it('finds a lexicon published after the catalog was cached', async () => {
    await refreshLexicons();
    serveAssets([
      ...ASSETS,
      {
        name: 'lexicon-de.txt',
        size: 3,
        browser_download_url: `${BASE}/lexicon-de.txt`,
      } as (typeof ASSETS)[number],
    ]);
    await expect(downloadLexicon('lexicon-de.txt')).resolves.toMatchObject({
      downloaded: true,
    });
  });

  it('checks disk space first and starts nothing when it is missing', async () => {
    mockSpace.mockResolvedValueOnce({ success: false, message: 'full' });
    await expect(downloadLexicon('lexicon-vi.txt')).rejects.toMatchObject({
      code: 'DOWNLOAD_DISK_SPACE_INSUFFICIENT',
    });
    expect(mockTasks).toHaveLength(0);
  });

  it('removes the partial file on a checksum mismatch', async () => {
    mockChecksum.mockResolvedValueOnce({
      success: false,
      error: 'DOWNLOAD_CHECKSUM_MISMATCH',
    });
    await expect(downloadLexicon('lexicon-vi.txt')).rejects.toMatchObject({
      code: 'DOWNLOAD_INTEGRITY_CHECKSUM_MISMATCH',
    });
    expect([...mockFs.keys()]).toEqual([]);
  });

  it('rejects a truncated download', async () => {
    mockTaskPlans.push(complete(2));
    await expect(downloadLexicon('lexicon-vi.txt')).rejects.toMatchObject({
      code: 'DOWNLOAD_INTEGRITY_TRUNCATED',
    });
    expect([...mockFs.keys()]).toEqual([]);
  });

  it('cancels through the signal and leaves no file', async () => {
    const controller = new AbortController();
    mockTaskPlans.push(() => {});
    const run = downloadLexicon('lexicon-vi.txt', {
      signal: controller.signal,
    }).catch((e: unknown) => e);
    for (let i = 0; i < 100 && mockTasks.length === 0; i += 1) {
      await new Promise<void>((r) => setImmediate(r));
    }
    controller.abort();
    expect(await run).toMatchObject({ name: 'AbortError' });
    expect([...mockFs.keys()]).toEqual([]);
  });
});

describe('downloaded lexicons', () => {
  it('lists, locates and deletes', async () => {
    await downloadLexicon('lexicon-vi.txt');
    expect(await listDownloadedLexicons()).toEqual([
      {
        fileName: 'lexicon-vi.txt',
        sourceId: 'github_k2_fsa',
        path: `${DIR}/lexicon-vi.txt`,
        sizeBytes: 3,
        languageId: 'vi',
        language: 'vi',
      },
    ]);
    expect(await getLexiconPath('lexicon-vi.txt')).toBe(
      `${DIR}/lexicon-vi.txt`
    );
    expect(await getLexiconPath('lexicon-en-us.txt')).toBeNull();
    expect(await deleteLexicon('lexicon-vi.txt')).toBe(true);
    expect(await deleteLexicon('lexicon-vi.txt')).toBe(false);
    expect(await listDownloadedLexicons()).toEqual([]);
  });
});
