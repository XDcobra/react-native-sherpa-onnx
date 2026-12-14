/**
 * `source` omitted or 'default' on the id based local functions means "where the
 * model is installed": the category's default source first, then any other source
 * (a catalog lookup falls back to other sources, so ensureModel can install there).
 */
const mockFiles = new Map<string, string>();
const mockDirs = new Set<string>();

jest.mock('@dr.pogodin/react-native-fs', () => ({
  DocumentDirectoryPath: '/docs',
  exists: jest.fn(async (p: string) => mockFiles.has(p) || mockDirs.has(p)),
  readDir: jest.fn(async (dir: string) =>
    [...mockDirs]
      .filter(
        (d) => d.startsWith(`${dir}/`) && !d.slice(dir.length + 1).includes('/')
      )
      .map((d) => ({
        name: d.slice(dir.length + 1),
        path: d,
        size: 0,
        isDirectory: () => true,
        isFile: () => false,
      }))
  ),
  readFile: jest.fn(async (p: string) => mockFiles.get(p) ?? ''),
  writeFile: jest.fn(async (p: string, c: string) => {
    mockFiles.set(p, c);
  }),
}));
jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    // The SDK's one delete (never follows links): a file or a whole tree, missing is fine.
    removeFileTree: jest.fn(async (p: string) => {
      for (const key of [...mockFiles.keys(), ...mockDirs]) {
        if (key === p || key.startsWith(`${p}/`)) {
          mockFiles.delete(key);
          mockDirs.delete(key);
        }
      }
    }),
  },
}));
jest.mock('../../detect', () => ({
  detectModelsBatch: jest.fn(async (inputs: unknown[]) =>
    inputs.map(() => ({ matched: false }))
  ),
  detectModelResultMatchesCategory: jest.fn(() => true),
}));
jest.mock('../downloadEvents', () => ({ emitModelsListUpdated: jest.fn() }));
jest.mock('../registry', () => ({ clearMemoryCacheForCategory: jest.fn() }));
jest.mock('../validation', () => ({
  removeDirectoryRecursive: jest.fn(),
  removeModelTempDirs: jest.fn(),
  resolveActualModelDir: jest.fn(async (d: string) => d),
}));

import { deleteModel, getModelPath, isModelDownloaded } from '../localModels';
import {
  getModelDir,
  getModelsBaseDir,
  getSourceModelsBaseDir,
} from '../paths';
import { resolveSourceIdForCategory } from '../sourceResolution';
import { getDefaultSourceForCategory } from '../sources/registry';
import { ModelCategory } from '../types';

const category = ModelCategory.Tts;

function install(sourceId: string, id: string) {
  const dir = getModelDir(category, id, sourceId);
  mockDirs.add(`${getModelsBaseDir(category)}/sources`);
  mockDirs.add(getSourceModelsBaseDir(category, sourceId));
  mockDirs.add(dir);
  mockFiles.set(`${dir}/manifest.json`, JSON.stringify({ model: { id } }));
  mockFiles.set(`${dir}/.ready`, 'ready');
  return dir;
}

beforeEach(() => {
  mockFiles.clear();
  mockDirs.clear();
});

describe('default source of the local model functions', () => {
  const defaultSourceId = getDefaultSourceForCategory(category);

  it("resolves 'default' and an omitted source to the category's default source", () => {
    expect(resolveSourceIdForCategory(category)).toBe(defaultSourceId);
    expect(resolveSourceIdForCategory(category, 'default')).toBe(
      defaultSourceId
    );
    expect(resolveSourceIdForCategory(category, 'huggingface')).toBe(
      'huggingface'
    );
  });

  it('finds a model installed from the default source without a source', async () => {
    const dir = install(defaultSourceId, 'm1');
    expect(await isModelDownloaded(category, 'm1')).toBe(true);
    expect(await getModelPath(category, 'm1')).toBe(dir);
    expect(await getModelPath(category, 'm1', { source: 'default' })).toBe(dir);
  });

  it('finds a model installed from another source without a source', async () => {
    const dir = install('huggingface', 'm2');
    expect(defaultSourceId).not.toBe('huggingface');
    expect(await isModelDownloaded(category, 'm2')).toBe(true);
    expect(await getModelPath(category, 'm2')).toBe(dir);
    expect(await getModelPath(category, 'm2', { source: 'default' })).toBe(dir);
  });

  it('prefers the default source when two sources hold the id', async () => {
    const dir = install(defaultSourceId, 'm3');
    install('huggingface', 'm3');
    expect(await getModelPath(category, 'm3')).toBe(dir);
  });

  it('keeps an explicit source exact', async () => {
    install('huggingface', 'm4');
    expect(await getModelPath(category, 'm4', { source: 'other' })).toBeNull();
    expect(await isModelDownloaded(category, 'm4', { source: 'other' })).toBe(
      false
    );
    expect(await getModelPath(category, 'm4', { source: 'huggingface' })).toBe(
      getModelDir(category, 'm4', 'huggingface')
    );
  });

  it('returns null for a model that is not installed', async () => {
    expect(await getModelPath(category, 'missing')).toBeNull();
    expect(await isModelDownloaded(category, 'missing')).toBe(false);
  });

  it('deleteModel without a source removes the model where it is installed', async () => {
    install('huggingface', 'm5');
    await deleteModel(category, 'm5');
    expect(await isModelDownloaded(category, 'm5')).toBe(false);
  });
});
