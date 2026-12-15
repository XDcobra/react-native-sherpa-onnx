/**
 * A model id is one folder name and an asset path stays inside its model folder: ids and paths
 * that could address anything else reject with DOWNLOAD_INVALID_ARGUMENT, before any delete.
 */
jest.mock('@dr.pogodin/react-native-fs', () => ({
  DocumentDirectoryPath: '/docs',
  exists: jest.fn(async () => false),
  readDir: jest.fn(async () => []),
  readFile: jest.fn(async () => ''),
  writeFile: jest.fn(async () => undefined),
}));
jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: { removeFileTree: jest.fn(async () => undefined) },
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { deleteModel } from '../localModels';
import { getAssetDestPath, getModelDir } from '../paths';
import { ModelCategory } from '../types';

const native = SherpaOnnx as unknown as { removeFileTree: jest.Mock };
const BAD_IDS = ['', '.', '..', 'a/b', '../x', 'a\\b', 'a\0b', '/abs', 'x/..'];

describe('model id validation', () => {
  beforeEach(() => native.removeFileTree.mockClear());

  it.each(BAD_IDS)('getModelDir rejects %j', (id) => {
    expect(() => getModelDir(ModelCategory.Stt, id, 'default')).toThrow(
      expect.objectContaining({ code: 'DOWNLOAD_INVALID_ARGUMENT' })
    );
  });

  it.each(BAD_IDS)('deleteModel rejects %j and deletes nothing', async (id) => {
    await expect(deleteModel(ModelCategory.Stt, id)).rejects.toMatchObject({
      code: 'DOWNLOAD_INVALID_ARGUMENT',
    });
    expect(native.removeFileTree).not.toHaveBeenCalled();
  });

  it('keeps ordinary ids working', () => {
    expect(
      getModelDir(ModelCategory.Stt, 'sherpa-onnx-whisper_tiny.en', 'x')
    ).toMatch(/\/sherpa-onnx-whisper_tiny\.en$/);
    expect(getModelDir(ModelCategory.Stt, '..hidden', 'x')).toMatch(
      /\/\.\.hidden$/
    );
  });
});

describe('asset destination validation', () => {
  it.each([
    '/etc/passwd',
    '\\evil',
    '../x',
    'a/../../x',
    'a\\..\\x',
    'C:\\x',
    'a\0b',
    '',
  ])('getAssetDestPath rejects %j', (relativePath) => {
    expect(() =>
      getAssetDestPath(ModelCategory.Stt, 'm', relativePath, 'default')
    ).toThrow(expect.objectContaining({ code: 'DOWNLOAD_INVALID_ARGUMENT' }));
  });

  it('keeps files and nested files inside the model folder', () => {
    const dir = getModelDir(ModelCategory.Stt, 'm', 'default');
    expect(
      getAssetDestPath(ModelCategory.Stt, 'm', 'model.onnx', 'default')
    ).toBe(`${dir}/model.onnx`);
    expect(
      getAssetDestPath(
        ModelCategory.Stt,
        'm',
        'espeak-ng-data/lang/en',
        'default'
      )
    ).toBe(`${dir}/espeak-ng-data/lang/en`);
    expect(
      getAssetDestPath(ModelCategory.Stt, 'm', 'a..b/c.bin', 'default')
    ).toBe(`${dir}/a..b/c.bin`);
  });
});
