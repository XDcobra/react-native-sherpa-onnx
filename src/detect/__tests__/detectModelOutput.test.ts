import {
  readDetectedModels,
  readDetectionSources,
  readNonEmptyDetectPathsMap,
} from '../detectModelOutput';

describe('readNonEmptyDetectPathsMap', () => {
  it('keeps only non-empty string values', () => {
    expect(
      readNonEmptyDetectPathsMap({
        ttsModel: '/a/model.onnx',
        tokens: '/a/tokens.txt',
        voices: '',
        lexicon: '   ',
      })
    ).toEqual({
      ttsModel: '/a/model.onnx',
      tokens: '/a/tokens.txt',
    });
  });

  it('passes every key native put through, none is listed here', () => {
    const native = {
      model: '/a/model.onnx',
      vocab: '/a/vocab.txt',
      patch_embed: '/a/patch_embed.onnx',
      patch_embed_data: '/a/patch_embed.onnx_data',
      pos_embed: '/a/pos_embed.onnx',
      qnn_context_binary: '/a/ctx.bin',
    };
    expect(readNonEmptyDetectPathsMap(native)).toEqual(native);
  });

  it('returns undefined for empty or invalid input', () => {
    expect(readNonEmptyDetectPathsMap(undefined)).toBeUndefined();
    expect(readNonEmptyDetectPathsMap({})).toBeUndefined();
  });
});

describe('readDetectionSources', () => {
  it('filters to known detection sources', () => {
    expect(
      readDetectionSources(['fileListing', 'invalid', 'nameOnly'])
    ).toEqual(['fileListing', 'nameOnly']);
  });
});

describe('readDetectedModels', () => {
  it('maps native detected model entries', () => {
    expect(
      readDetectedModels([
        { type: 'vits', modelDir: '/models/vits' },
        { type: 1, modelDir: '/bad' },
      ])
    ).toEqual([{ type: 'vits', modelDir: '/models/vits' }]);
  });
});
