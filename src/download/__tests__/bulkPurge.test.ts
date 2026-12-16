import { exists, readDir, readFile } from '@dr.pogodin/react-native-fs';
import { purgeAll } from '../bulkPurge';
import {
  deleteIncompleteDownload,
  getIncompleteDownloads,
} from '../downloadTask';
import {
  deleteIncompleteExtraction,
  getIncompleteExtractions,
} from '../modelExtraction';
import { getModelDir, getModelsBaseDir } from '../paths';
import { makeModelOperationKey } from '../activeModelOperations';
import { removeFileTree } from '../removeFileTree';
import { ModelCategory } from '../types';

jest.mock('../../NativeSherpaOnnx', () => ({
  getConstants: () => ({ noBackupDir: '/protected/sherpa-onnx' }),
}));
jest.mock('../removeFileTree', () => ({ removeFileTree: jest.fn() }));
jest.mock('../downloadTask', () => ({
  deleteIncompleteDownload: jest.fn(),
  getIncompleteDownloads: jest.fn(),
}));
jest.mock('../modelExtraction', () => ({
  deleteIncompleteExtraction: jest.fn(),
  getIncompleteExtractions: jest.fn(),
}));

it('purges incomplete-only sources on disk and honors protected source IDs', async () => {
  const root = `${getModelsBaseDir(ModelCategory.Stt)}/sources`;
  jest.mocked(exists).mockImplementation(async (path) => path === root);
  jest.mocked(readDir).mockImplementation(async (path) =>
    path === root
      ? [
          {
            name: 'private_models',
            path: `${root}/private_models`,
            size: 0,
            ctime: new Date(0),
            mtime: new Date(0),
            isDirectory: () => true,
            isFile: () => false,
          },
        ]
      : []
  );
  const model = { sourceId: 'private.models' };
  jest.mocked(getIncompleteDownloads).mockResolvedValue([
    { modelId: 'paused', model },
    { modelId: 'active', model },
    { modelId: 'stale', model: { sourceId: 'unrelated' } },
  ] as Awaited<ReturnType<typeof getIncompleteDownloads>>);
  jest
    .mocked(getIncompleteExtractions)
    .mockResolvedValue([{ modelId: 'unpacked', model }] as Awaited<
      ReturnType<typeof getIncompleteExtractions>
    >);

  await expect(
    purgeAll({ protectKeys: new Set(['stt:private.models:active']) })
  ).resolves.toEqual({
    deletedComplete: 0,
    deletedIncompleteDownloads: 2,
    deletedIncompleteExtractions: 1,
    skippedProtected: 1,
  });
  expect(getIncompleteDownloads).toHaveBeenCalledTimes(1);
  expect(getIncompleteDownloads).toHaveBeenCalledWith(ModelCategory.Stt, {
    source: 'private_models',
  });
  expect(deleteIncompleteDownload).toHaveBeenCalledWith(
    ModelCategory.Stt,
    'paused',
    'private.models'
  );
  expect(deleteIncompleteDownload).toHaveBeenCalledWith(
    ModelCategory.Stt,
    'stale',
    'private_models'
  );
  expect(deleteIncompleteExtraction).toHaveBeenCalledWith(
    ModelCategory.Stt,
    'unpacked',
    'private.models'
  );
});

it('finds a LanguageId-only installation once and respects its protection key', async () => {
  const category = ModelCategory.LanguageId;
  const sourceId = 'private.models';
  const id = 'language-only';
  const root = getModelsBaseDir(category) + '/sources';
  const source = root + '/private_models';
  const dir = getModelDir(category, id, sourceId);
  const paths = new Set([
    root,
    source,
    dir,
    dir + '/manifest.json',
    dir + '/.ready',
  ]);
  jest.mocked(exists).mockImplementation(async (path) => paths.has(path));
  jest.mocked(readDir).mockImplementation(async (path) => {
    const child = path === root ? source : path === source ? dir : undefined;
    return child
      ? [
          {
            name: child.split('/').pop()!,
            path: child,
            size: 0,
            ctime: new Date(0),
            mtime: new Date(0),
            isDirectory: () => true,
            isFile: () => false,
          },
        ]
      : [];
  });
  jest
    .mocked(readFile)
    .mockResolvedValue(JSON.stringify({ model: { category, sourceId, id } }));
  jest.mocked(getIncompleteDownloads).mockResolvedValue([]);
  jest.mocked(getIncompleteExtractions).mockResolvedValue([]);
  jest.mocked(removeFileTree).mockClear();
  const protectKeys = new Set([makeModelOperationKey(category, id, sourceId)]);
  await expect(purgeAll({ protectKeys })).resolves.toMatchObject({
    skippedProtected: 1,
    deletedComplete: 0,
  });
  expect(removeFileTree).not.toHaveBeenCalled();
  await expect(purgeAll({ protectKeys: new Set() })).resolves.toMatchObject({
    deletedComplete: 1,
  });
  expect(removeFileTree).toHaveBeenCalledWith(dir);
});
