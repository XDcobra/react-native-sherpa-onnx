jest.mock('../../detect/validateCustomModelPaths', () => {
  const helpers = jest.requireActual(
    '../../detect/customModelPathRequirements'
  );
  return {
    ...helpers,
    getCustomModelPathRequirements: jest.fn(
      async (_category: string, modelType: string) => {
        if (modelType === 'ct_transformer') {
          return {
            fields: [{ key: 'ct_transformer', required: true, kind: 'file' }],
          };
        }
        return {
          fields: [
            { key: 'cnn_bilstm', required: true, kind: 'file' },
            { key: 'bpe_vocab', required: true, kind: 'file' },
          ],
        };
      }
    ),
    validateCustomModelPaths: jest.fn(async () => ({ ok: true })),
  };
});

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      files: jest.fn(async (sources: Record<string, unknown>) => {
        const out: Record<string, string> = {};
        for (const [key, value] of Object.entries(sources)) {
          const path = (value as { path?: string })?.path;
          if (path) out[key] = path;
        }
        return out;
      }),
    }
  )
);

import {
  assertPunctuationCustomConfig,
  assertStreamingPunctuationCustomConfig,
  resolvePunctuationCustomConfigPaths,
  resolveStreamingPunctuationCustomConfigPaths,
  PunctuationErrorCode,
} from '../customConfig';
import {
  getCustomModelPathRequirements,
  validateCustomModelPaths,
} from '../../detect/validateCustomModelPaths';

const mockGetRequirements = getCustomModelPathRequirements as jest.Mock;
const mockValidate = validateCustomModelPaths as jest.Mock;

describe('assertPunctuationCustomConfig', () => {
  const fsPath = (path: string) => ({ kind: 'fs' as const, path });

  it('accepts FileSource values', () => {
    expect(() =>
      assertPunctuationCustomConfig({
        ct_transformer: fsPath('/ct.onnx'),
      })
    ).not.toThrow();
  });

  it('throws PUNCTUATION_INVALID_ARGUMENT when a value is not a FileSource', () => {
    expect(() =>
      assertPunctuationCustomConfig({
        ct_transformer: '/ct.onnx',
      })
    ).toThrow(PunctuationErrorCode.INVALID_ARGUMENT);
  });
});

describe('assertStreamingPunctuationCustomConfig', () => {
  const fsPath = (path: string) => ({ kind: 'fs' as const, path });

  it('accepts FileSource values', () => {
    expect(() =>
      assertStreamingPunctuationCustomConfig({
        cnn_bilstm: fsPath('/cnn.onnx'),
        bpe_vocab: fsPath('/bpe.vocab'),
      })
    ).not.toThrow();
  });
});

describe('resolvePunctuationCustomConfigPaths', () => {
  const fsPath = (path: string) => ({ kind: 'fs' as const, path });

  beforeEach(() => {
    jest.clearAllMocks();
    mockGetRequirements.mockResolvedValue({
      fields: [{ key: 'ct_transformer', required: true, kind: 'file' }],
    });
    mockValidate.mockResolvedValue({ ok: true });
  });

  it('rejects unknown keys using native schema', async () => {
    await expect(
      resolvePunctuationCustomConfigPaths('ct_transformer', {
        ct_transformer: fsPath('/ct.onnx'),
        unknownKey: fsPath('/x.onnx'),
      } as never)
    ).rejects.toThrow(PunctuationErrorCode.INVALID_ARGUMENT);
  });

  it('resolves paths via shared resolver', async () => {
    const paths = await resolvePunctuationCustomConfigPaths('ct_transformer', {
      ct_transformer: fsPath('/ct.onnx'),
    });
    expect(paths).toEqual({ ct_transformer: '/ct.onnx' });
    expect(mockValidate).toHaveBeenCalled();
  });
});

describe('resolveStreamingPunctuationCustomConfigPaths', () => {
  const fsPath = (path: string) => ({ kind: 'fs' as const, path });

  beforeEach(() => {
    jest.clearAllMocks();
    mockGetRequirements.mockResolvedValue({
      fields: [
        { key: 'cnn_bilstm', required: true, kind: 'file' },
        { key: 'bpe_vocab', required: true, kind: 'file' },
      ],
    });
    mockValidate.mockResolvedValue({ ok: true });
  });

  it('resolves both streaming paths', async () => {
    const paths = await resolveStreamingPunctuationCustomConfigPaths(
      'cnn_bilstm',
      {
        cnn_bilstm: fsPath('/cnn.onnx'),
        bpe_vocab: fsPath('/bpe.vocab'),
      }
    );
    expect(paths).toEqual({
      cnn_bilstm: '/cnn.onnx',
      bpe_vocab: '/bpe.vocab',
    });
  });
});
