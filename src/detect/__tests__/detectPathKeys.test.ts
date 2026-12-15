import { OCR_DETECT_PATH_KEYS, pickDetectPaths } from '../detectPathKeys';

describe('pickDetectPaths', () => {
  const keys = ['model', 'vocab'] as const;

  it('keeps known keys, trimmed', () => {
    expect(
      pickDetectPaths({ model: ' /a.onnx ', vocab: '/v.json' }, keys)
    ).toEqual({
      model: '/a.onnx',
      vocab: '/v.json',
    });
  });

  it('drops unknown keys', () => {
    expect(pickDetectPaths({ model: '/a', other: '/b' }, keys)).toEqual({
      model: '/a',
    });
  });

  it('drops empty, whitespace-only and non-string values', () => {
    expect(pickDetectPaths({ model: '  ', vocab: 3 }, keys)).toBeUndefined();
    expect(pickDetectPaths({ model: '', vocab: null }, keys)).toBeUndefined();
  });

  it('returns undefined for non-object input and for nothing kept', () => {
    expect(pickDetectPaths(undefined, keys)).toBeUndefined();
    expect(pickDetectPaths(null, keys)).toBeUndefined();
    expect(pickDetectPaths('x', keys)).toBeUndefined();
    expect(pickDetectPaths({}, keys)).toBeUndefined();
  });

  it('works with a category list', () => {
    expect(
      pickDetectPaths({ rec_dict: '/d.txt', nope: '/x' }, OCR_DETECT_PATH_KEYS)
    ).toEqual({
      rec_dict: '/d.txt',
    });
  });
});
