import { resolveFileSource } from '../resolveModelInput';

jest.mock('@dr.pogodin/react-native-fs', () => ({
  exists: jest.fn(async () => true),
  readDir: jest.fn(async () => []),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    resolveAppBaseDir: jest.fn(async () => '/app/base'),
    resolveBundledAssetPath: jest.fn(async (p: string) => `/bundle/${p}`),
    copyFile: jest.fn(),
  },
}));

describe('resolveModelInput direct file support', () => {
  it('resolves direct .onnx file in fs source to directory for detect', async () => {
    const res = await resolveFileSource(
      {
        kind: 'fs',
        path: '/path/to/my-model.onnx',
      },
      'detect'
    );
    expect(res.modelDir).toBe('/path/to');
    expect(res.assetName).toBe('my-model');
  });

  it('resolves direct .ort file in fs source to directory for detect', async () => {
    const res = await resolveFileSource(
      {
        kind: 'fs',
        path: '/path/to/my-model.ort',
      },
      'detect'
    );
    expect(res.modelDir).toBe('/path/to');
    expect(res.assetName).toBe('my-model');
  });

  it('resolves direct .onnx file in fs source directly for model init', async () => {
    const res = await resolveFileSource(
      {
        kind: 'fs',
        path: '/path/to/my-model.onnx',
      },
      'dir'
    );
    expect(res).toBe('/path/to/my-model.onnx');
  });

  it('resolves standard directory in fs source for model init', async () => {
    const res = await resolveFileSource(
      {
        kind: 'fs',
        path: '/path/to/model-dir',
      },
      'dir'
    );
    expect(res).toBe('/path/to/model-dir');
  });
});

describe('resolveFileSource file mode rejects what is not a FileSource', () => {
  it.each([['/a/b.fst'], [undefined], [null], [{ kind: 'bogus' }]])(
    'rejects %p with FILEIO_INVALID_ARGUMENT',
    async (value) => {
      await expect(
        resolveFileSource(value as never, 'file')
      ).rejects.toMatchObject({ code: 'FILEIO_INVALID_ARGUMENT' });
    }
  );
});

describe('resolveFileSource is the single resolver', () => {
  it('resolves a map of file sources in files mode', async () => {
    await expect(
      resolveFileSource(
        {
          a: { kind: 'fs', path: '/m/a.fst' },
          b: { kind: 'fs', path: '/m/b.fst' },
        },
        'files'
      )
    ).resolves.toEqual({ a: '/m/a.fst', b: '/m/b.fst' });
  });

  it('rejects a bad entry of files mode with FILEIO_INVALID_ARGUMENT', async () => {
    await expect(
      resolveFileSource({ a: '/m/a.fst' as never }, 'files')
    ).rejects.toMatchObject({ code: 'FILEIO_INVALID_ARGUMENT' });
  });

  it('exports no other resolver variant', () => {
    const mod = jest.requireActual('../resolveModelInput');
    expect(Object.keys(mod).filter((k) => /^resolve/.test(k))).toEqual([
      'resolveFileSource',
    ]);
  });
});
