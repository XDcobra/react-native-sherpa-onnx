import {
  buildHuggingFaceFolderAssets,
  getHuggingFaceFileUrl,
  isIncludedHfModelPath,
} from '../hf-author-common';
import { isEspeakDataPath } from '../espeak-rules';

describe('espeak-ng-data in HF folder downloads', () => {
  it('recognises paths inside an espeak-ng-data directory', () => {
    expect(isEspeakDataPath('espeak-ng-data/phondata')).toBe(true);
    expect(isEspeakDataPath('espeak-ng-data/voices/!v/m1')).toBe(true);
    expect(isEspeakDataPath('pack\\espeak-ng-data\\phontab')).toBe(true);
    expect(isEspeakDataPath('model.onnx')).toBe(false);
    expect(isEspeakDataPath('espeak-ng-data')).toBe(false);
    expect(isEspeakDataPath('my-espeak-ng-data/file')).toBe(false);
  });

  it('keeps espeak-ng-data out of the included paths', () => {
    expect(isIncludedHfModelPath('espeak-ng-data/phondata')).toBe(false);
    expect(isIncludedHfModelPath('/espeak-ng-data/lang/gmw/en')).toBe(false);
    expect(isIncludedHfModelPath('model.onnx')).toBe(true);
    expect(isIncludedHfModelPath('tokens.txt')).toBe(true);
    expect(isIncludedHfModelPath('.git/config')).toBe(false);
  });

  it('leaves the data out of the asset list, so sizes and checksums follow', () => {
    const assets = buildHuggingFaceFolderAssets('owner/repo', 'main', [
      { rfilename: 'model.onnx', size: 40, lfs: { size: 40, sha256: 'AB' } },
      { rfilename: 'tokens.txt', size: 5 },
      { rfilename: 'espeak-ng-data/phondata', size: 30 },
      {
        rfilename: 'espeak-ng-data/voices/en',
        size: 3,
        lfs: { size: 3, sha256: 'CD' },
      },
    ]);

    expect(assets.map((a) => a.relativePath)).toEqual([
      'model.onnx',
      'tokens.txt',
    ]);
    expect(assets.reduce((sum, a) => sum + (a.bytes ?? 0), 0)).toBe(45);
  });
});

describe('Hugging Face file URLs', () => {
  it('encodes a revision and each filename path component', () => {
    expect(
      getHuggingFaceFileUrl('owner/repo', 'refs/pr/7', 'onnx/a #?.onnx')
    ).toBe(
      'https://huggingface.co/owner/repo/resolve/refs%2Fpr%2F7/onnx/a%20%23%3F.onnx'
    );
  });

  it.each(['../weights.onnx', 'onnx/./weights.onnx', '/weights.onnx'])(
    'rejects an invalid repository-relative path (%s)',
    (file) => {
      expect(() =>
        buildHuggingFaceFolderAssets('owner/repo', 'main', [
          { rfilename: file },
        ])
      ).toThrow('DOWNLOAD_INVALID_ARGUMENT');
    }
  );
});
