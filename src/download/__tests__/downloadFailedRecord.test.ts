import { runPostDownloadProcessing } from '../postDownloadProcessing';
import {
  deleteIncompleteDownload,
  downloadModel,
  getIncompleteDownloads,
  pauseDownload,
  resumeDownload,
} from '../downloadTask';
import { extractTarBz2 } from '../../extraction/extractTarBz2';
import {
  getDownloadFailedPath,
  getDownloadStatePath,
  getExtractionStatePath,
  getManifestPath,
  getModelDir,
  getReadyMarkerPath,
} from '../paths';
import { refreshModels, getModelById } from '../registry';
import { ModelCategory, type ModelMeta } from '../types';

type FsEntry = { type: 'file' | 'dir'; size: number; content?: string };

var mockFsEntries = new Map<string, FsEntry>();
var mockCreatedTasks: MockTask[] = [];
var mockTaskBehaviors: Array<(task: MockTask) => void> = [];
var mockValidateFiles = jest.fn(async (_dir: string, _cat: unknown) => ({
  success: true as boolean,
  message: undefined as string | undefined,
}));
var mockValidateChecksum = jest.fn(async (_path: string, _sha: string) => ({
  success: true as boolean,
  error: undefined as undefined | 'DOWNLOAD_CHECKSUM_MISMATCH',
}));

function mockNorm(path: string): string {
  return path.replace(/\\/g, '/').replace(/\/+/g, '/').replace(/\/$/, '');
}
function mockParent(path: string): string {
  const idx = path.lastIndexOf('/');
  return idx <= 0 ? '/' : path.slice(0, idx);
}
function mockEnsureDir(path: string): void {
  let curr = '';
  for (const part of mockNorm(path).split('/').filter(Boolean)) {
    curr += `/${part}`;
    if (!mockFsEntries.has(curr)) {
      mockFsEntries.set(curr, { type: 'dir', size: 0 });
    }
  }
}
function mockWriteFile(path: string, size: number, content = ''): void {
  const p = mockNorm(path);
  mockEnsureDir(mockParent(p));
  mockFsEntries.set(p, { type: 'file', size, content });
}
function mockRemove(path: string): void {
  const target = mockNorm(path);
  for (const key of [...mockFsEntries.keys()]) {
    if (key === target || key.startsWith(`${target}/`)) {
      mockFsEntries.delete(key);
    }
  }
}
function mockReadDir(path: string) {
  const base = mockNorm(path);
  const out = new Map<string, { name: string; path: string; e: FsEntry }>();
  for (const [p, e] of mockFsEntries.entries()) {
    if (!p.startsWith(`${base}/`)) continue;
    const head = p.slice(base.length + 1).split('/')[0]!;
    const childPath = `${base}/${head}`;
    const child = mockFsEntries.get(childPath) ?? e;
    out.set(childPath, { name: head, path: childPath, e: child });
  }
  return [...out.values()].map(({ name, path: p, e }) => ({
    name,
    path: p,
    size: e.size,
    isDirectory: () => e.type === 'dir',
    isFile: () => e.type === 'file',
  }));
}

class MockTask {
  handlers: {
    progress?: (e: { bytesDownloaded: number; bytesTotal: number }) => void;
    done?: () => void;
    error?: (e: { error?: string; errorCode?: number }) => void;
  } = {};
  constructor(
    public readonly id: string,
    public readonly url: string,
    public readonly destination: string
  ) {}
  progress(cb: NonNullable<MockTask['handlers']['progress']>) {
    this.handlers.progress = cb;
    return this;
  }
  done(cb: NonNullable<MockTask['handlers']['done']>) {
    this.handlers.done = cb;
    return this;
  }
  error(cb: NonNullable<MockTask['handlers']['error']>) {
    this.handlers.error = cb;
    return this;
  }
  start() {
    (mockTaskBehaviors.shift() ?? mockCompleteWith(1))(this);
  }
  stop() {}
  async pause() {}
  async resume() {}
}

function mockCompleteWith(bytes: number): (task: MockTask) => void {
  return (task) => {
    mockWriteFile(task.destination, bytes, 'x'.repeat(bytes));
    task.handlers.progress?.({ bytesDownloaded: bytes, bytesTotal: bytes });
    task.handlers.done?.();
  };
}

jest.mock('@dr.pogodin/react-native-fs', () => ({
  __esModule: true,
  DocumentDirectoryPath: '/docs',
  exists: jest.fn(async (p: string) => mockFsEntries.has(mockNorm(p))),
  mkdir: jest.fn(async (p: string) => mockEnsureDir(p)),
  readFile: jest.fn(async (p: string) => {
    const e = mockFsEntries.get(mockNorm(p));
    if (!e || e.type !== 'file') throw new Error(`ENOENT: ${p}`);
    return e.content ?? '';
  }),
  writeFile: jest.fn(async (p: string, data: string) =>
    mockWriteFile(p, data.length, data)
  ),
  unlink: jest.fn(async (p: string) => mockRemove(p)),
  readDir: jest.fn(async (p: string) => mockReadDir(p)),
  stat: jest.fn(async (p: string) => {
    const e = mockFsEntries.get(mockNorm(p));
    if (!e) throw new Error(`ENOENT: ${p}`);
    return { size: e.size, isFile: () => e.type === 'file' };
  }),
  moveFile: jest.fn(async (from: string, to: string) => {
    const e = mockFsEntries.get(mockNorm(from));
    if (!e) throw new Error(`ENOENT: ${from}`);
    mockWriteFile(to, e.size, e.content);
    mockFsEntries.delete(mockNorm(from));
  }),
}));

jest.mock('../../NativeSherpaOnnx', () => ({ __esModule: true, default: {} }));

jest.mock('../foregroundDownload', () => ({
  __esModule: true,
  cancelForegroundDownload: jest.fn(async () => {}),
  createForegroundDownloadTask: jest.fn(
    (args: { id: string; url: string; destination: string }) => {
      const task = new MockTask(args.id, args.url, args.destination);
      mockCreatedTasks.push(task);
      return task;
    }
  ),
}));

jest.mock('../sources/registry', () => ({
  __esModule: true,
  getSource: jest.fn(() => ({})),
  buildSourceFetchContext: jest.fn(() => ({ headers: {} })),
}));

jest.mock('../../extraction/extractTarBz2', () => ({
  __esModule: true,
  extractTarBz2: jest.fn(),
}));

jest.mock('../registry', () => ({
  __esModule: true,
  refreshModels: jest.fn(async () => []),
  getModelById: jest.fn(),
}));

jest.mock('../downloadEvents', () => ({
  __esModule: true,
  emitDownloadProgress: jest.fn(),
  emitModelsListUpdated: jest.fn(),
}));

jest.mock('../validation', () => {
  const actual = jest.requireActual('../validation');
  return {
    ...actual,
    checkDiskSpace: jest.fn(async () => ({ success: true, message: '' })),
    validateChecksum: (path: string, sha: string) =>
      mockValidateChecksum(path, sha),
    validateExtractedFiles: (dir: string, cat: unknown) =>
      mockValidateFiles(dir, cat),
  };
});

jest.mock('../localModels', () => ({
  __esModule: true,
  listDownloadedModels: jest.fn(async () => []),
}));

jest.mock('../modelExtraction', () => ({
  __esModule: true,
  consumePausedExtractionRequest: jest.fn(() => false),
}));

const MODEL_ID = 'sherpa-onnx-zipvoice-distill-int8-zh-en-emilia';
const SOURCE_ID = 'github_k2_fsa';
const CAT = ModelCategory.Tts;
const LEXICON_SHA = 'cd'.repeat(32);

function makeModel(overrides: Partial<ModelMeta> = {}): ModelMeta {
  return {
    id: MODEL_ID,
    displayName: 'ZipVoice',
    sourceId: SOURCE_ID,
    category: CAT,
    modelType: 'zipvoice',
    languages: ['zh', 'en'],
    layout: { kind: 'archive', format: 'tar.bz2', extract: true },
    assets: [
      {
        relativePath: `${MODEL_ID}.tar.bz2`,
        url: 'https://example.invalid/zipvoice.tar.bz2',
        bytes: 100,
      },
    ],
    supplements: [
      {
        relativePath: 'lexicon-en-us.txt',
        url: 'https://example.invalid/lexicon-en-us.txt',
        bytes: 10,
        sha256: LEXICON_SHA,
      },
    ],
    bytes: 110,
    ...overrides,
  };
}

const modelDir = getModelDir(CAT, MODEL_ID, SOURCE_ID);
const packDir = `${modelDir}/${MODEL_ID}`;
const archivePath = `${modelDir}.tar.bz2`;
const statePath = getDownloadStatePath(CAT, MODEL_ID, SOURCE_ID);
const extractionStatePath = getExtractionStatePath(CAT, MODEL_ID, SOURCE_ID);
const failedPath = getDownloadFailedPath(CAT, MODEL_ID, SOURCE_ID);
const readyPath = getReadyMarkerPath(CAT, MODEL_ID, SOURCE_ID);

const has = (path: string) => mockFsEntries.has(path);
const readFailed = () =>
  JSON.parse(mockFsEntries.get(failedPath)?.content ?? 'null');

const mockedExtract = extractTarBz2 as jest.Mock;
const mockedGetModelById = getModelById as jest.Mock;

function extractWritesPack() {
  mockedExtract.mockImplementation(async (_a: string, target: string) => {
    mockWriteFile(`${target}/${MODEL_ID}/model.onnx`, 40);
    mockWriteFile(`${target}/${MODEL_ID}/tokens.txt`, 5);
    mockWriteFile(`${target}/${MODEL_ID}/lexicon.txt`, 5);
    return { success: true, sha256: 'aa'.repeat(32) };
  });
}

function runPost(
  model: ModelMeta,
  extra: Partial<Parameters<typeof runPostDownloadProcessing>[0]> = {}
) {
  return runPostDownloadProcessing({
    category: CAT,
    id: MODEL_ID,
    model,
    downloadPath: archivePath,
    modelDir,
    isArchive: true,
    statePath,
    getDownloadedList: async () => [],
    ...extra,
  });
}

/** A failed run that left what `finish` keeps: the extracted pack, no archive. */
async function failSupplements() {
  mockTaskBehaviors.push((task) =>
    task.handlers.error?.({ error: 'HTTP 404', errorCode: 404 })
  );
  await expect(runPost(makeModel())).rejects.toThrow('HTTP 404');
}

beforeEach(() => {
  mockFsEntries = new Map();
  mockCreatedTasks = [];
  mockTaskBehaviors = [];
  mockValidateFiles.mockReset();
  mockValidateFiles.mockResolvedValue({ success: true, message: undefined });
  mockValidateChecksum.mockReset();
  mockValidateChecksum.mockResolvedValue({ success: true, error: undefined });
  mockedExtract.mockReset();
  extractWritesPack();
  (refreshModels as jest.Mock).mockClear();
  mockedGetModelById.mockReset();
  mockedGetModelById.mockImplementation(async () => makeModel());
  mockWriteFile(archivePath, 100);
  mockWriteFile(statePath, 2, '{}');
  mockWriteFile(extractionStatePath, 2, '{}');
});

describe('failure record per step', () => {
  it('truncated archive: extract / download, nothing stays', async () => {
    mockWriteFile(archivePath, 50);
    await expect(runPost(makeModel())).rejects.toMatchObject({
      code: 'DOWNLOAD_INTEGRITY_TRUNCATED',
    });
    expect(readFailed()).toMatchObject({
      modelId: MODEL_ID,
      sourceId: SOURCE_ID,
      phase: 'failed',
      failedStep: 'extract',
      errorCode: 'DOWNLOAD_INTEGRITY_TRUNCATED',
      retryFrom: 'download',
    });
    expect(typeof readFailed().failedAt).toBe('string');
    expect(has(archivePath)).toBe(false);
    expect(has(modelDir)).toBe(false);
    expect(has(statePath)).toBe(false);
    expect(has(extractionStatePath)).toBe(false);
  });

  it('extraction failed: extract / download, archive and partial dir removed', async () => {
    mockedExtract.mockImplementation(async (_a: string, target: string) => {
      mockWriteFile(`${target}/${MODEL_ID}/model.onnx`, 10);
      throw new Error('No space left on device');
    });
    await expect(runPost(makeModel())).rejects.toThrow('No space left');
    expect(readFailed()).toMatchObject({
      failedStep: 'extract',
      errorCode: 'DOWNLOAD_EXTRACT_FAILED',
      message: 'No space left on device',
      retryFrom: 'download',
    });
    expect(has(archivePath)).toBe(false);
    expect(has(modelDir)).toBe(false);
    expect(has(extractionStatePath)).toBe(false);
  });

  it('checksum mismatch: checksum / download, nothing stays', async () => {
    await expect(
      runPost(makeModel({ sha256: 'bb'.repeat(32) }))
    ).rejects.toMatchObject({ code: 'DOWNLOAD_INTEGRITY_CHECKSUM_MISMATCH' });
    expect(readFailed()).toMatchObject({
      failedStep: 'checksum',
      errorCode: 'DOWNLOAD_INTEGRITY_CHECKSUM_MISMATCH',
      retryFrom: 'download',
    });
    expect(has(archivePath)).toBe(false);
    expect(has(modelDir)).toBe(false);
  });

  it('extracted files invalid: validate / download, nothing stays', async () => {
    mockValidateFiles.mockResolvedValue({
      success: false,
      message: 'no model file',
    });
    await expect(runPost(makeModel())).rejects.toMatchObject({
      code: 'DOWNLOAD_VALIDATION_FAILED',
    });
    expect(readFailed()).toMatchObject({
      failedStep: 'validate',
      errorCode: 'DOWNLOAD_VALIDATION_FAILED',
      retryFrom: 'download',
    });
    expect(has(archivePath)).toBe(false);
    expect(has(modelDir)).toBe(false);
  });

  it('supplement failed: supplements / finish, extracted dir stays, archive removed', async () => {
    await failSupplements();
    expect(readFailed()).toMatchObject({
      failedStep: 'supplements',
      errorCode: 'DOWNLOAD_NETWORK_FAILED',
      retryFrom: 'finish',
    });
    expect(has(archivePath)).toBe(false);
    expect(has(`${packDir}/model.onnx`)).toBe(true);
    expect(has(readyPath)).toBe(false);
    expect(has(statePath)).toBe(false);
    expect(has(extractionStatePath)).toBe(false);
  });

  it('keeps the archive after a supplement failure when asked to keep it', async () => {
    mockTaskBehaviors.push((task) =>
      task.handlers.error?.({ error: 'HTTP 404', errorCode: 404 })
    );
    await expect(
      runPost(makeModel(), { deleteArchiveAfterExtract: false })
    ).rejects.toThrow();
    expect(has(archivePath)).toBe(true);
  });

  it('writing the ready marker failed: finalize / finish', async () => {
    mockTaskBehaviors.push(mockCompleteWith(10));
    const fs = jest.requireMock('@dr.pogodin/react-native-fs') as {
      writeFile: jest.Mock;
    };
    const original = fs.writeFile.getMockImplementation()!;
    fs.writeFile.mockImplementation(async (p: string, d: string, e: string) => {
      if (p === readyPath) throw new Error('disk full');
      return original(p, d, e);
    });
    try {
      await expect(runPost(makeModel())).rejects.toThrow('disk full');
    } finally {
      fs.writeFile.mockImplementation(original);
    }
    expect(readFailed()).toMatchObject({
      failedStep: 'finalize',
      errorCode: 'DOWNLOAD_FINALIZE_FAILED',
      retryFrom: 'finish',
    });
    expect(has(`${packDir}/lexicon-en-us.txt`)).toBe(true);
    expect(has(archivePath)).toBe(false);
  });

  it('an abort keeps the old resume behaviour: no record, files and state stay', async () => {
    const controller = new AbortController();
    mockedExtract.mockImplementation(async () => {
      controller.abort();
      const e = new Error('Extraction aborted');
      e.name = 'AbortError';
      throw e;
    });
    await expect(
      runPost(makeModel(), { signal: controller.signal })
    ).rejects.toMatchObject({ name: 'AbortError' });
    expect(has(failedPath)).toBe(false);
    expect(has(archivePath)).toBe(true);
    expect(has(statePath)).toBe(true);
  });
});

describe('listing', () => {
  it('returns the failed entry with step, code, message, retryFrom and time', async () => {
    await failSupplements();
    const list = await getIncompleteDownloads(CAT, { source: SOURCE_ID });
    expect(list).toHaveLength(1);
    expect(list[0]).toMatchObject({
      modelId: MODEL_ID,
      category: CAT,
      phase: 'failed',
      failedStep: 'supplements',
      errorCode: 'DOWNLOAD_NETWORK_FAILED',
      message: 'HTTP 404',
      retryFrom: 'finish',
    });
    expect(list[0]).toHaveProperty('failedAt');
    expect(list[0]).toHaveProperty('model.id', MODEL_ID);
  });

  it('is passive: listing starts no download and no extraction', async () => {
    await failSupplements();
    mockCreatedTasks = [];
    mockedExtract.mockClear();
    await getIncompleteDownloads(CAT, { source: SOURCE_ID });
    await getIncompleteDownloads(CAT, { source: SOURCE_ID });
    expect(mockCreatedTasks).toHaveLength(0);
    expect(mockedExtract).not.toHaveBeenCalled();
    expect(has(failedPath)).toBe(true);
  });

  it('drops a stale record when the model is installed', async () => {
    await failSupplements();
    mockWriteFile(readyPath, 5, 'ready');
    expect(await getIncompleteDownloads(CAT, { source: SOURCE_ID })).toEqual(
      []
    );
    expect(has(failedPath)).toBe(false);
  });
});

describe('retry', () => {
  it('finish: fetches only the supplement, writes ready marker, clears the record', async () => {
    await failSupplements();
    mockCreatedTasks = [];
    mockedExtract.mockClear();
    mockTaskBehaviors.push(mockCompleteWith(10));

    const result = await resumeDownload(CAT, MODEL_ID, { source: SOURCE_ID });

    expect(result.modelId).toBe(MODEL_ID);
    expect(mockedExtract).not.toHaveBeenCalled();
    expect(mockCreatedTasks).toHaveLength(1);
    expect(mockCreatedTasks[0]?.url).toBe(
      'https://example.invalid/lexicon-en-us.txt'
    );
    expect(has(`${packDir}/lexicon-en-us.txt`)).toBe(true);
    expect(has(readyPath)).toBe(true);
    expect(has(getManifestPath(CAT, MODEL_ID, SOURCE_ID))).toBe(true);
    expect(has(failedPath)).toBe(false);
    expect(has(statePath)).toBe(false);
    expect(has(archivePath)).toBe(false);
  });

  it('finish: a failing retry writes a fresh record', async () => {
    await failSupplements();
    const first = readFailed().failedAt;
    mockTaskBehaviors.push((task) =>
      task.handlers.error?.({ error: 'HTTP 503', errorCode: 503 })
    );
    await expect(
      resumeDownload(CAT, MODEL_ID, { source: SOURCE_ID })
    ).rejects.toThrow('HTTP 503');
    expect(readFailed()).toMatchObject({
      message: 'HTTP 503',
      retryFrom: 'finish',
    });
    expect(readFailed().failedAt >= first).toBe(true);
    expect(has(`${packDir}/model.onnx`)).toBe(true);
  });

  it('download: refreshes the catalog digest, downloads again and clears the record', async () => {
    mockWriteFile(archivePath, 50);
    await expect(runPost(makeModel())).rejects.toThrow();
    expect(readFailed().retryFrom).toBe('download');

    mockTaskBehaviors.push(mockCompleteWith(100), mockCompleteWith(10));
    const result = await resumeDownload(CAT, MODEL_ID, { source: SOURCE_ID });

    expect(refreshModels).toHaveBeenCalledWith(CAT, {
      forceRefresh: true,
      source: SOURCE_ID,
    });
    expect(mockCreatedTasks[0]?.url).toBe(
      'https://example.invalid/zipvoice.tar.bz2'
    );
    expect(result.modelId).toBe(MODEL_ID);
    expect(has(readyPath)).toBe(true);
    expect(has(failedPath)).toBe(false);
  });

  it('download: a failing retry writes a fresh record', async () => {
    mockWriteFile(archivePath, 50);
    await expect(runPost(makeModel())).rejects.toThrow();
    mockTaskBehaviors.push(mockCompleteWith(50));
    await expect(
      resumeDownload(CAT, MODEL_ID, { source: SOURCE_ID })
    ).rejects.toMatchObject({ code: 'DOWNLOAD_INTEGRITY_TRUNCATED' });
    expect(readFailed()).toMatchObject({
      failedStep: 'extract',
      retryFrom: 'download',
    });
  });
});

describe('clearing the record', () => {
  it('deleteIncompleteDownload removes the record and the kept model dir', async () => {
    await failSupplements();
    await deleteIncompleteDownload(CAT, MODEL_ID, SOURCE_ID);
    expect(has(failedPath)).toBe(false);
    expect(has(modelDir)).toBe(false);
    expect(await getIncompleteDownloads(CAT, { source: SOURCE_ID })).toEqual(
      []
    );
  });

  it('a fresh downloadModel removes the record (also with overwrite)', async () => {
    await failSupplements();
    mockTaskBehaviors.push((task) =>
      task.handlers.error?.({ error: 'offline', errorCode: 1 })
    );
    await expect(
      downloadModel(CAT, MODEL_ID, { source: SOURCE_ID, overwrite: true })
    ).rejects.toThrow('offline');
    expect(has(failedPath)).toBe(false);
  });
});

/** Lets pending mocked I/O run until `done()` holds. */
const until = async (done: () => boolean) => {
  for (let i = 0; i < 200 && !done(); i += 1) {
    await new Promise<void>((resolve) => setImmediate(resolve));
  }
};

describe('pause while the supplements are fetched', () => {
  /** Runs post-processing until the supplement task is pending, then pauses it. */
  async function pauseSupplements(extra: Parameters<typeof runPost>[1] = {}) {
    mockTaskBehaviors.push(() => {});
    const run = runPost(makeModel(), extra);
    const settled = run.catch((e: unknown) => e);
    await until(() => mockCreatedTasks.length === 1);
    expect(mockCreatedTasks).toHaveLength(1);
    await pauseDownload(CAT, MODEL_ID, SOURCE_ID);
    const error = await settled;
    expect(error).toMatchObject({ name: 'PauseError' });
  }

  it('keeps the extracted dir, drops the archive and lists a paused finish entry', async () => {
    await pauseSupplements();
    expect(has(`${packDir}/model.onnx`)).toBe(true);
    expect(has(archivePath)).toBe(false);
    expect(has(extractionStatePath)).toBe(false);
    expect(has(failedPath)).toBe(false);
    expect(has(readyPath)).toBe(false);

    const list = await getIncompleteDownloads(CAT, { source: SOURCE_ID });
    expect(list).toHaveLength(1);
    expect(list[0]).toMatchObject({
      modelId: MODEL_ID,
      phase: 'downloading',
      resumeFrom: 'finish',
    });
  });

  it('keeps the archive when asked to keep it', async () => {
    await pauseSupplements({ deleteArchiveAfterExtract: false });
    expect(has(archivePath)).toBe(true);
  });

  it('resume runs only the finishing step and clears the state', async () => {
    await pauseSupplements();
    mockCreatedTasks = [];
    mockedExtract.mockClear();
    mockTaskBehaviors.push(mockCompleteWith(10));

    const result = await resumeDownload(CAT, MODEL_ID, { source: SOURCE_ID });

    expect(result.modelId).toBe(MODEL_ID);
    expect(mockedExtract).not.toHaveBeenCalled();
    expect(mockCreatedTasks).toHaveLength(1);
    expect(mockCreatedTasks[0]?.url).toBe(
      'https://example.invalid/lexicon-en-us.txt'
    );
    expect(has(`${packDir}/lexicon-en-us.txt`)).toBe(true);
    expect(has(readyPath)).toBe(true);
    expect(has(getManifestPath(CAT, MODEL_ID, SOURCE_ID))).toBe(true);
    expect(has(statePath)).toBe(false);
    expect(has(failedPath)).toBe(false);
    expect(await getIncompleteDownloads(CAT, { source: SOURCE_ID })).toEqual(
      []
    );
  });

  it('resume with the model dir gone downloads again', async () => {
    await pauseSupplements();
    mockRemove(modelDir);
    mockCreatedTasks = [];
    mockTaskBehaviors.push(mockCompleteWith(100), mockCompleteWith(10));
    await resumeDownload(CAT, MODEL_ID, { source: SOURCE_ID });
    expect(mockCreatedTasks[0]?.url).toBe(
      'https://example.invalid/zipvoice.tar.bz2'
    );
    expect(has(readyPath)).toBe(true);
  });

  it('a second pause keeps the finish entry', async () => {
    await pauseSupplements();
    mockCreatedTasks = [];
    mockTaskBehaviors.push(() => {});
    const resumed = resumeDownload(CAT, MODEL_ID, {
      source: SOURCE_ID,
    }).catch((e: unknown) => e);
    await until(() => mockCreatedTasks.length === 1);
    await pauseDownload(CAT, MODEL_ID, SOURCE_ID);
    expect(await resumed).toMatchObject({ name: 'PauseError' });
    const list = await getIncompleteDownloads(CAT, { source: SOURCE_ID });
    expect(list[0]).toMatchObject({
      phase: 'downloading',
      resumeFrom: 'finish',
    });
  });

  it('a cancel during the supplements still keeps the old resume behaviour', async () => {
    const controller = new AbortController();
    mockTaskBehaviors.push(() => {});
    const run = runPost(makeModel(), { signal: controller.signal }).catch(
      (e: unknown) => e
    );
    await until(() => mockCreatedTasks.length === 1);
    controller.abort();
    expect(await run).toMatchObject({ name: 'AbortError' });
    expect(has(failedPath)).toBe(false);
    expect(has(statePath)).toBe(true);
    expect(has(`${packDir}/model.onnx`)).toBe(true);
  });

  it('a transfer pause lists resumeFrom download', async () => {
    mockWriteFile(
      statePath,
      2,
      JSON.stringify({
        modelId: MODEL_ID,
        sourceId: SOURCE_ID,
        category: CAT,
        phase: 'downloading',
        downloadPath: archivePath,
        model: makeModel(),
      })
    );
    const list = await getIncompleteDownloads(CAT, { source: SOURCE_ID });
    expect(list[0]).toMatchObject({
      phase: 'downloading',
      resumeFrom: 'download',
    });
  });
});

describe('pause through downloadModel (archive flow)', () => {
  it('the paused-finish entry is listed as soon as the call rejects', async () => {
    mockTaskBehaviors.push(mockCompleteWith(100), () => {});
    const run = downloadModel(CAT, MODEL_ID, { source: SOURCE_ID }).catch(
      (e: unknown) => e
    );
    await until(() => mockCreatedTasks.length === 2);
    const paused = pauseDownload(CAT, MODEL_ID, SOURCE_ID);
    expect(await run).toMatchObject({ name: 'PauseError' });
    const list = await getIncompleteDownloads(CAT, { source: SOURCE_ID });
    expect(list[0]).toMatchObject({
      phase: 'downloading',
      resumeFrom: 'finish',
    });
    expect(has(`${packDir}/model.onnx`)).toBe(true);
    expect(has(archivePath)).toBe(false);
    await paused;
  });
});

describe('multi-asset folder flow', () => {
  const folderModel = () =>
    makeModel({
      layout: { kind: 'folder', format: 'none', extract: false },
      assets: [
        {
          relativePath: 'model.onnx',
          url: 'https://example.invalid/m',
          bytes: 40,
        },
        {
          relativePath: 'tokens.txt',
          url: 'https://example.invalid/t',
          bytes: 5,
        },
      ],
      bytes: 55,
    });

  beforeEach(() => {
    mockedGetModelById.mockImplementation(async () => folderModel());
    mockFsEntries.delete(archivePath);
    mockFsEntries.delete(extractionStatePath);
    mockFsEntries.delete(statePath);
  });

  it('a supplement failure keeps the failure record and the model dir', async () => {
    mockTaskBehaviors.push(mockCompleteWith(40), mockCompleteWith(5), (task) =>
      task.handlers.error?.({ error: 'HTTP 404', errorCode: 404 })
    );
    await expect(
      downloadModel(CAT, MODEL_ID, { source: SOURCE_ID })
    ).rejects.toThrow('HTTP 404');
    expect(readFailed()).toMatchObject({
      failedStep: 'supplements',
      retryFrom: 'finish',
    });
    expect(has(modelDir)).toBe(true);
    expect(has(statePath)).toBe(false);
  });

  it('a validation failure keeps its record (download) and removes the files', async () => {
    mockValidateFiles.mockResolvedValue({ success: false, message: 'bad' });
    mockTaskBehaviors.push(mockCompleteWith(40), mockCompleteWith(5));
    await expect(
      downloadModel(CAT, MODEL_ID, { source: SOURCE_ID })
    ).rejects.toMatchObject({ code: 'DOWNLOAD_VALIDATION_FAILED' });
    expect(readFailed()).toMatchObject({
      failedStep: 'validate',
      retryFrom: 'download',
    });
    expect(has(modelDir)).toBe(false);
  });

  it('a pause in the supplements keeps the model dir and a finish entry', async () => {
    mockTaskBehaviors.push(mockCompleteWith(40), mockCompleteWith(5), () => {});
    const run = downloadModel(CAT, MODEL_ID, { source: SOURCE_ID }).catch(
      (e: unknown) => e
    );
    await until(() => mockCreatedTasks.length === 3);
    await pauseDownload(CAT, MODEL_ID, SOURCE_ID);
    expect(await run).toMatchObject({ name: 'PauseError' });
    expect(has(modelDir)).toBe(true);
    const list = await getIncompleteDownloads(CAT, { source: SOURCE_ID });
    expect(list[0]).toMatchObject({
      phase: 'downloading',
      resumeFrom: 'finish',
    });
  });

  it('a cancel during the supplements cleans up like the archive flow', async () => {
    const controller = new AbortController();
    mockTaskBehaviors.push(mockCompleteWith(40), mockCompleteWith(5), () => {});
    const run = downloadModel(CAT, MODEL_ID, {
      source: SOURCE_ID,
      signal: controller.signal,
    }).catch((e: unknown) => e);
    await until(() => mockCreatedTasks.length === 3);
    controller.abort();
    expect(await run).toMatchObject({ name: 'AbortError' });
    expect(has(modelDir)).toBe(false);
    expect(has(statePath)).toBe(false);
    expect(has(failedPath)).toBe(false);
    expect(await getIncompleteDownloads(CAT, { source: SOURCE_ID })).toEqual(
      []
    );
  });

  it('a transfer-phase failure still cleans up', async () => {
    const fs = jest.requireMock('@dr.pogodin/react-native-fs') as {
      moveFile: jest.Mock;
    };
    fs.moveFile.mockRejectedValueOnce(new Error('rename failed'));
    mockTaskBehaviors.push(mockCompleteWith(40), mockCompleteWith(5));
    await expect(
      downloadModel(CAT, MODEL_ID, { source: SOURCE_ID })
    ).rejects.toThrow('rename failed');
    expect(has(modelDir)).toBe(false);
    expect(has(statePath)).toBe(false);
    expect(has(failedPath)).toBe(false);
  });
});
