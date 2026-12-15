import { exists, readDir } from '@dr.pogodin/react-native-fs';
import { purgeAll } from '../bulkPurge';
import {
  deleteIncompleteDownload,
  getIncompleteDownloads,
} from '../downloadTask';
import {
  deleteIncompleteExtraction,
  getIncompleteExtractions,
} from '../modelExtraction';
import { getModelsBaseDir } from '../paths';
import { ModelCategory } from '../types';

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
    deletedIncompleteDownloads: 1,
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
  expect(deleteIncompleteExtraction).toHaveBeenCalledWith(
    ModelCategory.Stt,
    'unpacked',
    'private.models'
  );
});
