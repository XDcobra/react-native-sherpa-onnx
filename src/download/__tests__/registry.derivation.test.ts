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
  return { detectModelsBatch: jest.fn(), detectModelResultMatchesCategory };
});

import { detectModelsBatch } from '../../detect';
import { CATALOG_DERIVATION_REVISION } from '../catalogDerivation';
import { getCachePath } from '../paths';
import {
  clearMemoryCacheForCategory,
  getModelsCacheStatus,
  listModels,
} from '../registry';
import { ModelCategory } from '../types';

const mockDetect = detectModelsBatch as jest.Mock;
const SOURCE = 'github_k2_fsa';
const STAMP = '2026-11-15T06:43:57.596Z';
const path = () => getCachePath(ModelCategory.Stt, SOURCE);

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

function writeCache(extra: Record<string, unknown> = {}) {
  mockFiles.set(
    path(),
    JSON.stringify({
      lastUpdated: STAMP,
      models: [entry('sherpa-onnx-streaming-zipformer-en-2023-06-21')],
      sourceId: SOURCE,
      ...extra,
    })
  );
}

const flush = () => new Promise((resolve) => setImmediate(resolve));

beforeEach(() => {
  mockFiles.clear();
  jest.clearAllMocks();
  clearMemoryCacheForCategory(ModelCategory.Stt);
  clearMemoryCacheForCategory(ModelCategory.Qnn);
  mockDetect.mockImplementation(async (inputs: unknown[]) =>
    inputs.map(() => ({
      matched: true,
      category: ModelCategory.Stt,
      modelType: 'transducer',
      languages: ['en'],
      quantization: 'unknown',
      sizeTier: 'unknown',
      isStreaming: true,
    }))
  );
});

describe('catalog cache derivation revision', () => {
  it('adds a QNN release hint to an old cache even when native detect fails', async () => {
    const cachePath = getCachePath(ModelCategory.Qnn, SOURCE);
    const id = 'sherpa-onnx-qnn-SM8450-binary-5-seconds-model';
    mockFiles.set(
      cachePath,
      JSON.stringify({
        lastUpdated: STAMP,
        derivationRevision: CATALOG_DERIVATION_REVISION - 1,
        models: [
          { ...entry(id), category: ModelCategory.Qnn, supportsQnn: true },
        ],
      })
    );
    mockDetect.mockRejectedValueOnce(new Error('native detect unavailable'));

    const [model] = await listModels(ModelCategory.Qnn, { source: SOURCE });
    expect(model?.qnnRelease).toEqual({
      soc: 'SM8450',
      windowSec: 5,
      streaming: false,
      stem: 'model',
    });
    await flush();
    expect(JSON.parse(mockFiles.get(cachePath)!).models[0].qnnRelease).toEqual(
      model?.qnnRelease
    );
  });

  it('derives a cache without a revision once and writes it back', async () => {
    writeCache();
    const [model] = await listModels(ModelCategory.Stt, { source: SOURCE });
    expect(model?.isStreaming).toBe(true);
    await flush();
    const stored = JSON.parse(mockFiles.get(path()) as string);
    expect(stored.derivationRevision).toBe(CATALOG_DERIVATION_REVISION);
    expect(stored.lastUpdated).toBe(STAMP);
    expect(stored.models[0].isStreaming).toBe(true);
  });

  it('reads a cache with the current revision without running detect', async () => {
    writeCache({ derivationRevision: CATALOG_DERIVATION_REVISION });
    const [model] = await listModels(ModelCategory.Stt, { source: SOURCE });
    expect(mockDetect).not.toHaveBeenCalled();
    expect(model?.isStreaming).toBe(false);
  });

  it('derives again when the stored revision is another one', async () => {
    writeCache({ derivationRevision: CATALOG_DERIVATION_REVISION - 1 });
    const [model] = await listModels(ModelCategory.Stt, { source: SOURCE });
    expect(mockDetect).toHaveBeenCalledTimes(1);
    expect(model?.isStreaming).toBe(true);
  });

  it('does not run detect on the second start after the write-back', async () => {
    writeCache();
    await listModels(ModelCategory.Stt, { source: SOURCE });
    await flush();
    clearMemoryCacheForCategory(ModelCategory.Stt);
    mockDetect.mockClear();
    const [model] = await listModels(ModelCategory.Stt, { source: SOURCE });
    expect(mockDetect).not.toHaveBeenCalled();
    expect(model?.isStreaming).toBe(true);
  });
});

describe('getModelsCacheStatus', () => {
  it('reads the timestamp without parsing or deriving the cache', async () => {
    writeCache();
    const status = await getModelsCacheStatus(ModelCategory.Stt, {
      source: SOURCE,
    });
    expect(status).toEqual({ lastUpdated: STAMP, source: 'cache' });
    expect(mockDetect).not.toHaveBeenCalled();
  });

  it('reports no timestamp for a missing file', async () => {
    expect(
      await getModelsCacheStatus(ModelCategory.Stt, { source: SOURCE })
    ).toEqual({ lastUpdated: null, source: 'cache' });
  });

  it('still rejects a truncated file', async () => {
    mockFiles.set(path(), `{"lastUpdated":"${STAMP}","models":[{"id":`);
    await expect(
      getModelsCacheStatus(ModelCategory.Stt, { source: SOURCE })
    ).rejects.toThrow();
  });

  it('answers from memory once the cache is loaded', async () => {
    writeCache();
    await listModels(ModelCategory.Stt, { source: SOURCE });
    mockFiles.delete(path());
    expect(
      (await getModelsCacheStatus(ModelCategory.Stt, { source: SOURCE }))
        .lastUpdated
    ).toBe(STAMP);
  });
});
