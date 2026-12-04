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
import { getCachePath } from '../paths';
import {
  clearMemoryCacheForCategory,
  listModels,
  refreshModels,
} from '../registry';
import { ModelCategory } from '../types';

const mockDetect = detectModelsBatch as jest.Mock;
const SOURCE = 'github_k2_fsa';

function staleEntry(id: string) {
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

function writeCache(lastUpdated: string) {
  mockFiles.set(
    getCachePath(ModelCategory.Stt, SOURCE),
    JSON.stringify({
      lastUpdated,
      sourceId: SOURCE,
      models: [staleEntry('sherpa-onnx-streaming-zipformer-en-2023-06-21')],
    })
  );
}

beforeEach(() => {
  mockFiles.clear();
  jest.clearAllMocks();
  clearMemoryCacheForCategory(ModelCategory.Stt);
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

describe('catalog cache re-derivation', () => {
  it('reads a stale isStreaming=false entry as streaming with the current detect', async () => {
    writeCache('2026-11-15T06:43:57.596Z');
    const [model] = await listModels(ModelCategory.Stt, { source: SOURCE });
    expect(model).toMatchObject({
      isStreaming: true,
      modelType: 'transducer',
      languages: ['en'],
    });
  });

  it('keeps stored values when the current detect does not recognise the id', async () => {
    writeCache('2026-11-15T06:43:57.596Z');
    mockDetect.mockImplementation(async (inputs: unknown[]) =>
      inputs.map(() => ({ matched: false }))
    );
    const [model] = await listModels(ModelCategory.Stt, { source: SOURCE });
    expect(model).toMatchObject({ isStreaming: false, modelType: 'unknown' });
  });

  it('keeps stored values when the native detect throws', async () => {
    writeCache('2026-11-15T06:43:57.596Z');
    mockDetect.mockRejectedValue(new Error('native down'));
    const [model] = await listModels(ModelCategory.Stt, { source: SOURCE });
    expect(model?.isStreaming).toBe(false);
  });

  it('a stale cache that cannot be refreshed is returned re-derived as fallback', async () => {
    writeCache('2026-11-15T06:43:57.596Z');
    const warn = jest.spyOn(console, 'warn').mockImplementation(() => {});
    const originalFetch = global.fetch;
    const fetchMock = jest.fn(async () => {
      throw new TypeError('Network request failed');
    });
    global.fetch = fetchMock as unknown as typeof fetch;
    try {
      const models = await refreshModels(ModelCategory.Stt, {
        source: SOURCE,
      });
      expect(fetchMock).toHaveBeenCalled();
      expect(models[0]?.isStreaming).toBe(true);
    } finally {
      global.fetch = originalFetch;
      warn.mockRestore();
    }
  });

  it('does not treat a cache stamped in the future as fresh', async () => {
    writeCache(new Date(Date.now() + 10 * 24 * 3600 * 1000).toISOString());
    const warn = jest.spyOn(console, 'warn').mockImplementation(() => {});
    const originalFetch = global.fetch;
    const fetchMock = jest.fn(async () => {
      throw new TypeError('Network request failed');
    });
    global.fetch = fetchMock as unknown as typeof fetch;
    try {
      await refreshModels(ModelCategory.Stt, { source: SOURCE });
      expect(fetchMock).toHaveBeenCalled();
    } finally {
      global.fetch = originalFetch;
      warn.mockRestore();
    }
  });

  it('does not refetch a fresh cache', async () => {
    writeCache(new Date().toISOString());
    const originalFetch = global.fetch;
    const fetchMock = jest.fn();
    global.fetch = fetchMock as unknown as typeof fetch;
    try {
      const models = await refreshModels(ModelCategory.Stt, {
        source: SOURCE,
      });
      expect(fetchMock).not.toHaveBeenCalled();
      expect(models[0]?.isStreaming).toBe(true);
    } finally {
      global.fetch = originalFetch;
    }
  });
});
