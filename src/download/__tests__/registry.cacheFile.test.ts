/**
 * The catalog cache is read and written through the native text methods, so a
 * non-ASCII model name survives the round trip and the failure modes of the old
 * RNFS path stay the same (missing file -> no cache, corrupt JSON -> throws).
 */
const mockFiles = new Map<string, string>();

jest.mock('@dr.pogodin/react-native-fs', () => ({
  DocumentDirectoryPath: '/mock/docs',
  mkdir: jest.fn(async () => {}),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    readText: jest.fn(async (src: { path: string }) => {
      const text = mockFiles.get(src.path);
      if (text === undefined) {
        throw Object.assign(new Error('not found'), {
          code: 'FILEIO_NOT_FOUND',
        });
      }
      return text;
    }),
    saveText: jest.fn(async (text: string, dest: { path: string }) => {
      mockFiles.set(dest.path, text);
      return { outputKind: 'fs', outputPath: dest.path };
    }),
  },
}));

jest.mock('../../detect', () => {
  const { detectModelResultMatchesCategory } = jest.requireActual(
    '../../detect/detectModel'
  );
  return {
    detectModelsBatch: jest.fn(async (inputs: unknown[]) =>
      inputs.map(() => ({ matched: false }))
    ),
    detectModelResultMatchesCategory,
  };
});

import { getCachePath } from '../paths';
import { clearMemoryCacheForCategory, listModels } from '../registry';
import { ModelCategory } from '../types';

const SOURCE = 'github_k2_fsa';
const NAMES = ['Modèle ü', '中文模型', 'Emoji 🎙️ model'];

function entry(id: string) {
  return {
    id,
    displayName: id,
    sourceId: SOURCE,
    layout: { kind: 'archive', format: 'tar.bz2', extract: true },
    assets: [],
    bytes: 1,
    category: ModelCategory.Stt,
    modelType: 'unknown',
    languages: [],
    isStreaming: false,
  };
}

function cacheJson(): string {
  return JSON.stringify({
    lastUpdated: new Date().toISOString(),
    sourceId: SOURCE,
    models: NAMES.map(entry),
  });
}

beforeEach(() => {
  mockFiles.clear();
  clearMemoryCacheForCategory(ModelCategory.Stt);
});

describe('catalog cache file', () => {
  it('lists non-ASCII model names from the cache file', async () => {
    mockFiles.set(getCachePath(ModelCategory.Stt, SOURCE), cacheJson());
    const models = await listModels(ModelCategory.Stt, { source: SOURCE });
    expect(models.map((m) => m.displayName).sort()).toEqual([...NAMES].sort());
  });

  it('round-trips non-ASCII names through write and read', async () => {
    const { writeTextFile, readTextFileOrNull } = jest.requireActual(
      '../../fileio/textFile'
    );
    const path = getCachePath(ModelCategory.Stt, SOURCE);
    await writeTextFile(path, cacheJson());
    expect(
      JSON.parse((await readTextFileOrNull(path)) as string).models.map(
        (m: { displayName: string }) => m.displayName
      )
    ).toEqual(NAMES);
  });

  it('returns null for a missing file', async () => {
    const { readTextFileOrNull } = jest.requireActual('../../fileio/textFile');
    expect(await readTextFileOrNull('/mock/docs/none.json')).toBeNull();
  });

  it('rethrows read errors other than not found', async () => {
    const native = jest.requireMock('../../NativeSherpaOnnx').default;
    native.readText.mockRejectedValueOnce(
      Object.assign(new Error('bad utf8'), { code: 'FILEIO_READ_FAILED' })
    );
    const { readTextFileOrNull } = jest.requireActual('../../fileio/textFile');
    await expect(readTextFileOrNull('/mock/docs/x.json')).rejects.toMatchObject(
      { code: 'FILEIO_READ_FAILED' }
    );
  });

  it('throws on corrupt JSON like before', async () => {
    mockFiles.set(getCachePath(ModelCategory.Stt, SOURCE), '{"models": [');
    await expect(
      listModels(ModelCategory.Stt, { source: SOURCE })
    ).rejects.toThrow();
  });
});
