import type * as DownloadSDK from '../index';

const mockLegacy = '/docs/sherpa-onnx/models/qnn';
const mockCurrent = '/protected/sherpa-onnx/models/qnn';
const mockFiles = new Map<string, string | null>();
const mockFailedRenames = new Set<string>();
let mockNoBackupDir = '/protected/sherpa-onnx';

function mockPut(path: string, value: string | null = null) {
  mockFiles.set(path, value);
  let parent = path.slice(0, path.lastIndexOf('/'));
  while (parent && !mockFiles.has(parent)) {
    mockFiles.set(parent, null);
    parent = parent.slice(0, parent.lastIndexOf('/'));
  }
}

const mockRename = jest.fn(async (relative: string) => {
  const from = `${mockLegacy}/${relative}`;
  const to = `${mockCurrent}/${relative}`;
  if (
    mockFailedRenames.has(relative) ||
    !mockFiles.has(from) ||
    mockFiles.has(to)
  ) {
    throw Object.assign(new Error('errno 13: Permission denied'), {
      code: 'DOWNLOAD_QNN_STORAGE_RENAME_FAILED',
    });
  }
  for (const [path, value] of [...mockFiles]) {
    if (path === from || path.startsWith(`${from}/`)) {
      mockPut(to + path.slice(from.length), value);
      mockFiles.delete(path);
    }
  }
});

jest.mock('@dr.pogodin/react-native-fs', () => ({
  DocumentDirectoryPath: '/docs',
  exists: jest.fn(async (path: string) => mockFiles.has(path)),
  mkdir: jest.fn(async (path: string) => mockPut(path)),
  readDir: jest.fn(async (dir: string) =>
    [...mockFiles.entries()]
      .filter(
        ([path]) =>
          path.startsWith(`${dir}/`) &&
          !path.slice(dir.length + 1).includes('/')
      )
      .map(([path, content]) => ({
        name: path.slice(dir.length + 1),
        path,
        isDirectory: () => content === null,
        isFile: () => content !== null,
        size: content?.length ?? 0,
      }))
  ),
  readFile: jest.fn(async (path: string) => mockFiles.get(path)),
  writeFile: jest.fn(async (path: string, text: string) => mockPut(path, text)),
  stat: jest.fn(async (path: string) => {
    if (!mockFiles.has(path)) throw new Error('missing');
    return { size: mockFiles.get(path)?.length ?? 0 };
  }),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    getConstants: () => ({ noBackupDir: mockNoBackupDir }),
    renameQnnStorageEntry: (path: string) => mockRename(path),
    cancelForegroundDownload: async () => undefined,
    readText: async () => {
      throw Object.assign(new Error('not found'), { code: 'FILEIO_NOT_FOUND' });
    },
    removeFileTree: async (root: string) => {
      for (const path of mockFiles.keys()) {
        if (path === root || path.startsWith(`${root}/`))
          mockFiles.delete(path);
      }
    },
  },
}));

jest.mock('../../detect', () => ({
  detectModelsBatch: jest.fn(async () => []),
}));

function loadSDK(): typeof DownloadSDK {
  let sdk!: typeof DownloadSDK;
  jest.isolateModules(() => {
    sdk = jest.requireActual('../index');
  });
  return sdk;
}

function model(id: string, sourceId: string, category = 'qnn') {
  return {
    id,
    category,
    sourceId,
    layout: { kind: 'archive', format: 'tar.bz2', extract: true },
    assets: [{ relativePath: `${id}.tar.bz2` }],
    bytes: 20,
  };
}

function addReady(
  root: string,
  id: string,
  sourceId = 'github_k2_fsa',
  category = 'qnn'
) {
  const dir = `${root}/sources/${sourceId}/${id}`;
  mockPut(`${dir}/.ready`, '');
  mockPut(
    `${dir}/manifest.json`,
    JSON.stringify({ model: model(id, sourceId, category) })
  );
  return dir;
}

function addInterrupted(
  root: string,
  id: string,
  sourceId: string,
  category = 'qnn'
) {
  const dir = `${root}/sources/${sourceId}`;
  const downloadPath = `${dir}/${id}.tar.bz2`;
  mockPut(downloadPath, 'partial');
  mockPut(
    `${dir}/.download-state-${id}.json`,
    JSON.stringify({
      downloadPath,
      sourceId,
      model: model(id, sourceId, category),
    })
  );
}

beforeEach(() => {
  mockRename.mockClear();
  mockFiles.clear();
  mockFailedRenames.clear();
  mockNoBackupDir = '/protected/sherpa-onnx';
});

it('uses the synchronous constant for QNN only and migrates once across concurrent calls and restarts', async () => {
  const sdk = loadSDK();
  const { Qnn, Stt } = sdk.ModelCategory;
  const old = addReady(mockLegacy, 'pack');
  expect(sdk.getModelsBaseDir(Qnn)).toBe(mockCurrent);
  expect(sdk.getModelsBaseDir(Stt)).toBe('/docs/sherpa-onnx/models/stt');
  expect(mockRename).not.toHaveBeenCalled();

  const [list, downloaded] = await Promise.all([
    sdk.listDownloadedModels(Qnn),
    sdk.isModelDownloaded(Qnn, 'pack'),
  ]);
  expect(list.map((entry) => entry.id)).toEqual(['pack']);
  expect(downloaded).toBe(true);
  expect(mockRename).toHaveBeenCalledTimes(1);
  expect(mockRename).toHaveBeenCalledWith('sources/github_k2_fsa');
  expect(mockFiles.has(old)).toBe(false);
  expect(await sdk.getModelPath(Qnn, 'pack')).toBe(
    `${mockCurrent}/sources/github_k2_fsa/pack`
  );

  expect(await loadSDK().isModelDownloaded(Qnn, 'pack')).toBe(true);
  expect(mockRename).toHaveBeenCalledTimes(1);
});

it('keeps a failed rename at its old path through list, lookup and delete', async () => {
  const sdk = loadSDK();
  const { Qnn } = sdk.ModelCategory;
  const old = addReady(mockLegacy, 'locked');
  addReady(mockLegacy, 'movable');
  addReady(mockCurrent, 'new');
  mockFailedRenames.add('sources/github_k2_fsa/locked');
  const log = jest.spyOn(console, 'warn').mockImplementation(() => {});
  try {
    const list = await sdk.listDownloadedModelsWithMetadata(Qnn, {
      source: 'default',
    });
    expect(list.map((item) => item.model.id).sort()).toEqual([
      'locked',
      'movable',
      'new',
    ]);
    expect(log).toHaveBeenCalledWith(
      expect.stringContaining('locked'),
      expect.objectContaining({
        code: 'DOWNLOAD_QNN_STORAGE_RENAME_FAILED',
        message: 'errno 13: Permission denied',
      })
    );
    expect(await sdk.getModelPath(Qnn, 'locked')).toBe(old);
    expect(await sdk.getModelPath(Qnn, 'movable')).toBe(
      `${mockCurrent}/sources/github_k2_fsa/movable`
    );

    await sdk.deleteModel(Qnn, 'locked');
    expect(mockFiles.has(old)).toBe(false);
    expect(sdk.getModelDir(Qnn, 'locked', 'github_k2_fsa')).toContain(
      mockCurrent
    );
  } finally {
    log.mockRestore();
  }
});

it('moves a ready pack with its kept archive and stale failure record across retries', async () => {
  const sdk = loadSDK();
  const { Qnn } = sdk.ModelCategory;
  const source = 'sources/github_k2_fsa';
  const old = addReady(mockLegacy, 'pack');
  addReady(mockCurrent, 'other');
  mockPut(`${mockLegacy}/${source}/pack.tar.bz2`, 'archive');
  mockPut(
    `${mockLegacy}/${source}/.download-failed-pack.json`,
    'failure record'
  );
  mockFailedRenames.add(`${source}/pack.tar.bz2`);
  const log = jest.spyOn(console, 'warn').mockImplementation(() => {});
  try {
    expect(await sdk.getModelPath(Qnn, 'pack')).toBe(old);
    expect(
      mockFiles.get(`${mockCurrent}/${source}/.download-failed-pack.json`)
    ).toBe('failure record');
    expect(mockFiles.get(`${mockLegacy}/${source}/pack.tar.bz2`)).toBe(
      'archive'
    );

    log.mockClear();
    mockFailedRenames.clear();
    const restarted = loadSDK();
    expect(await restarted.getModelPath(Qnn, 'pack')).toBe(
      `${mockCurrent}/${source}/pack`
    );
    expect(mockFiles.has(old)).toBe(false);
    expect(mockFiles.get(`${mockCurrent}/${source}/pack.tar.bz2`)).toBe(
      'archive'
    );
    expect(log).not.toHaveBeenCalled();
  } finally {
    log.mockRestore();
  }
});

it('purges later categories and reports an unavailable QNN directory after all phases', async () => {
  const sdk = loadSDK();
  const oldQnn = addReady(mockLegacy, 'pack');
  const kwsRoot = '/docs/sherpa-onnx/models/kws';
  const ready = addReady(kwsRoot, 'ready', 'github_k2_fsa', 'kws');
  addInterrupted(kwsRoot, 'partial', 'github_k2_fsa', 'kws');
  mockNoBackupDir = '';

  await expect(sdk.purgeAll({ protectKeys: new Set() })).rejects.toMatchObject({
    code: 'DOWNLOAD_FILES_MISSING',
    message: expect.stringContaining('QNN no-backup storage is unavailable'),
  });
  expect(mockFiles.has(oldQnn)).toBe(true);
  expect(mockFiles.has(ready)).toBe(false);
  expect(
    mockFiles.has(`${kwsRoot}/sources/github_k2_fsa/partial.tar.bz2`)
  ).toBe(false);
});

it('rebases moved partial downloads and purges both roots including partial-only sources', async () => {
  const sdk = loadSDK();
  const { Qnn } = sdk.ModelCategory;
  addReady(mockLegacy, 'legacy');
  addReady(mockCurrent, 'new');
  addReady(mockCurrent, 'keep');
  addInterrupted(mockLegacy, 'moved-partial', 'migrated-source');
  addInterrupted(mockLegacy, 'legacy-partial', 'partial-source');
  addInterrupted(mockCurrent, 'new-partial', 'partial-source');
  addInterrupted(mockLegacy, 'duplicate-partial', 'partial-source');
  addInterrupted(mockCurrent, 'duplicate-partial', 'partial-source');
  mockFailedRenames.add('sources/github_k2_fsa/legacy');
  const log = jest.spyOn(console, 'warn').mockImplementation(() => {});
  try {
    const partial = await sdk.getIncompleteDownloads(Qnn, {
      source: 'migrated-source',
    });
    expect(partial).toEqual([
      expect.objectContaining({
        downloadPath: `${mockCurrent}/sources/migrated-source/moved-partial.tar.bz2`,
        bytesDownloaded: 7,
      }),
    ]);

    const result = await sdk.purgeAll({
      protectKeys: new Set(['qnn:github_k2_fsa:keep']),
    });
    expect(result).toMatchObject({
      deletedComplete: 2,
      deletedIncompleteDownloads: 4,
      skippedProtected: 1,
    });
    expect(
      (await sdk.listDownloadedModels(Qnn)).map((entry) => entry.id)
    ).toEqual(['keep']);
    expect(
      [...mockFiles.keys()].some((path) => path.endsWith('.tar.bz2'))
    ).toBe(false);
  } finally {
    log.mockRestore();
  }
});
