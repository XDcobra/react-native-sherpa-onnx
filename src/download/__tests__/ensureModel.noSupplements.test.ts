/**
 * The automatic English lexicon download is gone: an installed model is returned as it is,
 * even when a catalog cache written by an older version still lists `supplements`.
 */
const mockCreateTask = jest.fn();

jest.mock('@dr.pogodin/react-native-fs', () => ({
  __esModule: true,
  DocumentDirectoryPath: '/docs',
  exists: jest.fn(async () => false),
  stat: jest.fn(async () => ({ size: 0 })),
}));

jest.mock('../../NativeSherpaOnnx', () => ({ __esModule: true, default: {} }));

jest.mock('../foregroundDownload', () => ({
  __esModule: true,
  cancelForegroundDownload: jest.fn(async () => {}),
  createForegroundDownloadTask: (...args: unknown[]) => mockCreateTask(...args),
}));

jest.mock('../localModels', () => ({
  __esModule: true,
  isModelDownloaded: jest.fn(async () => true),
  getModelPath: jest.fn(async () => '/docs/models/tts/vits-piper-en_US-lessac'),
  deleteModel: jest.fn(),
  listDownloadedModels: jest.fn(async () => []),
}));

jest.mock('../registry', () => ({
  __esModule: true,
  getModelById: jest.fn(async () => ({
    id: 'vits-piper-en_US-lessac',
    displayName: 'lessac',
    sourceId: 'github_k2_fsa',
    layout: { kind: 'archive', format: 'tar.bz2', extract: true },
    assets: [{ relativePath: 'a.tar.bz2', url: 'https://example.invalid/a' }],
    supplements: [
      {
        relativePath: 'lexicon-en-us.txt',
        url: 'https://example.invalid/lexicon-en-us.txt',
      },
    ],
    bytes: 10,
    category: 'tts',
    modelType: 'vits',
    languages: ['en'],
  })),
  refreshModels: jest.fn(async () => []),
}));

import { ensureModel } from '../ensureModel';
import * as downloadIndex from '..';
import { ModelCategory } from '../types';

describe('ensureModel without supplements', () => {
  it('returns an installed model without fetching any lexicon', async () => {
    const result = await ensureModel(
      ModelCategory.Tts,
      'vits-piper-en_US-lessac'
    );
    expect(result).toEqual({
      modelId: 'vits-piper-en_US-lessac',
      localPath: '/docs/models/tts/vits-piper-en_US-lessac',
    });
    expect(mockCreateTask).not.toHaveBeenCalled();
  });

  it('exposes no supplement API any more', () => {
    const names = Object.keys(downloadIndex);
    expect(names.filter((n) => /supplement/i.test(n))).toEqual([]);
  });
});
