import { deleteIncompleteDownload, downloadModel } from '../downloadTask';
import { extractModel, deleteIncompleteExtraction } from '../modelExtraction';
import { cleanupLeastRecentlyUsed, deleteModel } from '../localModels';
import { purgeAll } from '../bulkPurge';
import { extractTarBz2 } from '../../extraction/extractTarBz2';
import {
  getDownloadStatePath,
  getExtractionStatePath,
  getManifestPath,
  getModelDir,
  getReadyMarkerPath,
  getSourceModelsBaseDir,
} from '../paths';
import { getModelById } from '../registry';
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

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    getConstants: () => ({ noBackupDir: '/protected/sherpa-onnx' }),
    // The SDK's one delete (never follows links); a missing path is fine, like mockRemove.
    removeFileTree: jest.fn(async (p: string) => mockRemove(p)),
  },
}));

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
  getDefaultSourceForCategory: jest.fn(() => 'default'),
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

// The native `resolveAssetPath` target. It is app-owned: other models (for example
// ones delivered by PAD/ODR and extracted by the app) live here, also under an id
// the download manager uses.
const MODEL_ID = 'shared-id';
const SOURCE_ID = 'github_k2_fsa';
const CAT = ModelCategory.Stt;
const nativeDir = `/docs/models/${MODEL_ID}`;
const nativeFile = `${nativeDir}/model.onnx`;

const model: ModelMeta = {
  id: MODEL_ID,
  displayName: 'Shared',
  sourceId: SOURCE_ID,
  category: CAT,
  modelType: 'whisper',
  languages: ['en'],
  layout: { kind: 'archive', format: 'tar.bz2', extract: true },
  assets: [
    {
      relativePath: `${MODEL_ID}.tar.bz2`,
      url: 'https://example.invalid/a.tar.bz2',
      bytes: 100,
    },
  ],
  bytes: 100,
};

const modelDir = getModelDir(CAT, MODEL_ID, SOURCE_ID);
const archivePath = `${modelDir}.tar.bz2`;
const statePath = getDownloadStatePath(CAT, MODEL_ID, SOURCE_ID);
const extractionStatePath = getExtractionStatePath(CAT, MODEL_ID, SOURCE_ID);
const readyPath = getReadyMarkerPath(CAT, MODEL_ID, SOURCE_ID);
const manifestPath = getManifestPath(CAT, MODEL_ID, SOURCE_ID);
const tmpDir = `${getSourceModelsBaseDir(
  CAT,
  SOURCE_ID
)}/.tmp-${MODEL_ID}-active`;
// Another model whose id starts with `${MODEL_ID}-`: its temp dir must survive.
const otherTmpDir = `${getSourceModelsBaseDir(
  CAT,
  SOURCE_ID
)}/.tmp-${MODEL_ID}-other-active`;
const has = (path: string) => mockFsEntries.has(path);

function seedInstalled(id: string, at: string) {
  mockWriteFile(`${getModelDir(CAT, id, SOURCE_ID)}/model.onnx`, 40);
  mockWriteFile(getReadyMarkerPath(CAT, id, SOURCE_ID), 1, '1');
  mockWriteFile(
    getManifestPath(CAT, id, SOURCE_ID),
    80,
    JSON.stringify({
      model: { ...model, id },
      downloadedAt: at,
      lastUsed: at,
      sizeOnDisk: 40,
    })
  );
}

/** Everything the download manager owns for the id, as an installed model. */
function seedManagerFiles() {
  mockWriteFile(`${modelDir}/model.onnx`, 40);
  mockWriteFile(archivePath, 100);
  mockWriteFile(statePath, 2, '{}');
  mockWriteFile(extractionStatePath, 2, '{}');
  seedInstalled(MODEL_ID, '2020-01-01T00:00:00.000Z');
  mockWriteFile(`${tmpDir}/partial.bin`, 5);
  mockWriteFile(`${otherTmpDir}/partial.bin`, 5);
}

function expectManagerFilesGone() {
  expect(has(modelDir)).toBe(false);
  expect(has(readyPath)).toBe(false);
  expect(has(manifestPath)).toBe(false);
  expect(has(archivePath)).toBe(false);
  expect(has(statePath)).toBe(false);
  expect(has(extractionStatePath)).toBe(false);
  expect(has(tmpDir)).toBe(false);
  expect(has(otherTmpDir)).toBe(true);
}

function expectNativeDirUntouched() {
  expect(has(nativeDir)).toBe(true);
  expect(has(nativeFile)).toBe(true);
}

beforeEach(() => {
  mockFsEntries = new Map();
  mockCreatedTasks = [];
  mockTaskBehaviors = [];
  mockValidateFiles.mockReset();
  mockValidateFiles.mockResolvedValue({ success: true, message: undefined });
  mockValidateChecksum.mockReset();
  mockValidateChecksum.mockResolvedValue({ success: true, error: undefined });
  (extractTarBz2 as jest.Mock).mockReset();
  (getModelById as jest.Mock).mockReset();
  (getModelById as jest.Mock).mockImplementation(async () => model);
  mockWriteFile(nativeFile, 40);
});

describe('the native asset dir Documents/models/{id} is left alone', () => {
  it('deleteModel removes the manager files only', async () => {
    seedManagerFiles();
    await deleteModel(CAT, MODEL_ID, SOURCE_ID);
    expectManagerFilesGone();
    expectNativeDirUntouched();
  });

  it('deleteIncompleteDownload removes the manager files only', async () => {
    seedManagerFiles();
    mockWriteFile(statePath, 40, JSON.stringify({ downloadPath: archivePath }));
    await deleteIncompleteDownload(CAT, MODEL_ID, SOURCE_ID);
    expect(has(modelDir)).toBe(false);
    expect(has(archivePath)).toBe(false);
    expect(has(statePath)).toBe(false);
    expect(has(tmpDir)).toBe(false);
    expect(has(otherTmpDir)).toBe(true);
    expectNativeDirUntouched();
  });

  it('deleteIncompleteExtraction removes the manager files only', async () => {
    seedManagerFiles();
    await deleteIncompleteExtraction(CAT, MODEL_ID, SOURCE_ID);
    expect(has(modelDir)).toBe(false);
    expect(has(extractionStatePath)).toBe(false);
    expect(has(tmpDir)).toBe(false);
    expect(has(otherTmpDir)).toBe(true);
    expectNativeDirUntouched();
  });

  it('a cancelled download cleans up the manager files only', async () => {
    const controller = new AbortController();
    mockTaskBehaviors.push((task) => {
      mockWriteFile(task.destination, 100);
      controller.abort();
      task.handlers.done?.();
    });
    await expect(
      downloadModel(CAT, MODEL_ID, {
        source: SOURCE_ID,
        signal: controller.signal,
      })
    ).rejects.toMatchObject({ name: 'AbortError' });
    // The rejection waits for the cleanup: no tick wait before inspecting.
    expect(has(statePath)).toBe(false);
    expect(has(readyPath)).toBe(false);
    expectNativeDirUntouched();
  });

  it('aborting through the signal rejects only after the cleanup finished', async () => {
    const controller = new AbortController();
    mockTaskBehaviors.push((task) => {
      mockWriteFile(task.destination, 100);
      mockWriteFile(statePath, 2, '{}');
      mockWriteFile(`${tmpDir}/partial.bin`, 5);
      // Abort while the transfer runs; the task never reports done.
      controller.abort();
    });
    await expect(
      downloadModel(CAT, MODEL_ID, {
        source: SOURCE_ID,
        signal: controller.signal,
      })
    ).rejects.toMatchObject({ name: 'AbortError' });
    expect(has(archivePath)).toBe(false);
    expect(has(statePath)).toBe(false);
    expect(has(readyPath)).toBe(false);
    expect(has(tmpDir)).toBe(false);
    expectNativeDirUntouched();
  });

  it('a cancelled extraction cleans up the manager files only', async () => {
    const controller = new AbortController();
    mockWriteFile(archivePath, 100);
    (extractTarBz2 as jest.Mock).mockImplementation(
      async (_a: string, target: string) => {
        mockWriteFile(`${target}/partial.bin`, 5);
        controller.abort();
        const e = new Error('Extraction aborted');
        e.name = 'AbortError';
        throw e;
      }
    );
    await expect(
      extractModel(CAT, MODEL_ID, {
        source: SOURCE_ID,
        signal: controller.signal,
        enableIntegrityProbe: false,
      })
    ).rejects.toMatchObject({ name: 'AbortError' });
    expect(has(modelDir)).toBe(false);
    expect(has(extractionStatePath)).toBe(false);
    expectNativeDirUntouched();
  });

  it('LRU cleanup removes the manager files only', async () => {
    seedManagerFiles();
    const otherDir = getModelDir(CAT, 'other-model', SOURCE_ID);
    seedInstalled('other-model', '2025-01-01T00:00:00.000Z');
    const removed = await cleanupLeastRecentlyUsed(CAT, {
      source: SOURCE_ID,
      keepCount: 1,
      maxModelsToDelete: 1,
    });
    expect(removed).toEqual([MODEL_ID]);
    expect(has(modelDir)).toBe(false);
    expect(has(otherDir)).toBe(true);
    expectNativeDirUntouched();
  });

  it('purgeAll removes the manager files only', async () => {
    seedManagerFiles();
    const result = await purgeAll({ protectKeys: new Set() });
    expect(result.deletedComplete).toBeGreaterThan(0);
    expectManagerFilesGone();
    expectNativeDirUntouched();
  });
});
