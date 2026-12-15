import {
  buildTtsInitBridgeOptions,
  toNativeSynthesisOptions,
} from '../ttsNativeBridge';

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/vits-piper-en'),
      file: jest.fn(async (source: { path: string }) => source.path),
    }
  )
);

jest.mock('../customConfig', () => ({
  resolveTtsLexiconSources: jest.fn(async (_type: unknown, lexicon: unknown) =>
    ([] as Array<{ path: string }>)
      .concat(lexicon as never)
      .map((l) => l.path)
      .join(',')
  ),
  resolveTtsCustomConfigPaths: jest.fn(async () => ({
    ttsModel: '/model.onnx',
    tokens: '/tokens.txt',
  })),
}));

describe('ttsNativeBridge rule files', () => {
  const base = {
    modelSource: { kind: 'fs', path: '/models/vits-piper-en' },
    modelType: 'vits',
  } as const;

  it('resolves ruleFsts and ruleFars FileSources (single or list) to comma lists', async () => {
    const bridge = await buildTtsInitBridgeOptions({
      ...base,
      ruleFsts: [
        { kind: 'fs', path: '/r/a.fst' },
        { kind: 'fs', path: '/r/b.fst' },
      ],
      ruleFars: { kind: 'fs', path: '/r/c.far' },
    });
    expect(bridge).toMatchObject({
      ruleFsts: '/r/a.fst,/r/b.fst',
      ruleFars: '/r/c.far',
    });
  });

  it.each(['ruleFsts', 'ruleFars'])(
    'rejects a %s plain path string with TTS_INVALID_ARGUMENT',
    async (key) => {
      await expect(
        buildTtsInitBridgeOptions({ ...base, [key]: '/r/a.fst' } as never)
      ).rejects.toMatchObject({ code: 'TTS_INVALID_ARGUMENT' });
    }
  );
});

describe('ttsNativeBridge', () => {
  it('buildTtsInitBridgeOptions maps auto TTS options to bridge map', async () => {
    const bridge = await buildTtsInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/vits-piper-en' },
      modelType: 'vits',
      debug: true,
      quantization: 'fp16',
      modelOptions: { vits: { noiseScale: 0.667 } },
    });
    expect(bridge).toEqual({
      initMode: 'auto',
      modelDir: '/models/vits-piper-en',
      modelType: 'vits',
      debug: true,
      noiseScale: 0.667,
      quantization: 'fp16',
    });
  });

  it('buildTtsInitBridgeOptions passes the explicit lexicon of an auto init', async () => {
    const bridge = await buildTtsInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/vits-piper-en' },
      modelType: 'kokoro',
      lexicon: [
        { kind: 'fs', path: '/lex/a.txt' },
        { kind: 'fs', path: '/lex/b.txt' },
      ],
    });
    expect(bridge).toMatchObject({
      initMode: 'auto',
      modelType: 'kokoro',
      lexicon: '/lex/a.txt,/lex/b.txt',
    });
    const without = await buildTtsInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/vits-piper-en' },
    });
    expect(without).not.toHaveProperty('lexicon');
  });

  it('buildTtsInitBridgeOptions maps custom TTS options to modelPaths', async () => {
    const bridge = await buildTtsInitBridgeOptions({
      initMode: 'custom',
      modelType: 'vits',
      customConfig: {
        ttsModel: { kind: 'fs', path: '/model.onnx' },
        tokens: { kind: 'fs', path: '/tokens.txt' },
      },
    });
    expect(bridge.initMode).toBe('custom');
    expect(bridge.modelDir).toBeUndefined();
    expect(bridge.modelPaths).toEqual({
      ttsModel: '/model.onnx',
      tokens: '/tokens.txt',
    });
    expect(bridge.modelType).toBe('vits');
  });

  it('buildTtsInitBridgeOptions maps kitten customConfig without dataDir', async () => {
    const { resolveTtsCustomConfigPaths } = jest.requireMock('../customConfig');
    resolveTtsCustomConfigPaths.mockResolvedValueOnce({
      ttsModel: '/kitten.onnx',
      tokens: '/tokens.txt',
      voices: '/voices.bin',
      lexicon: '/lexicon-en-us.txt',
    });
    const bridge = await buildTtsInitBridgeOptions({
      initMode: 'custom',
      modelType: 'kitten',
      customConfig: {
        ttsModel: { kind: 'fs', path: '/kitten.onnx' },
        tokens: { kind: 'fs', path: '/tokens.txt' },
        voices: { kind: 'fs', path: '/voices.bin' },
        lexicon: { kind: 'fs', path: '/lexicon-en-us.txt' },
      },
    });
    expect(bridge.modelPaths).toEqual({
      ttsModel: '/kitten.onnx',
      tokens: '/tokens.txt',
      voices: '/voices.bin',
      lexicon: '/lexicon-en-us.txt',
    });
    expect(bridge.modelPaths).not.toHaveProperty('dataDir');
  });

  it('toNativeSynthesisOptions sends extra values as strings', () => {
    expect(
      toNativeSynthesisOptions({
        extra: { temperature: 0.7, max_frames: 400, eos: true, mode: 'fast' },
      })
    ).toEqual({
      extra: {
        temperature: '0.7',
        max_frames: '400',
        eos: 'true',
        mode: 'fast',
      },
    });
    expect(
      toNativeSynthesisOptions({
        extra: { a: undefined, b: null } as unknown as Record<string, string>,
      })
    ).toBeUndefined();
  });

  it('toNativeSynthesisOptions rejects extra values native cannot take', () => {
    expect(() =>
      toNativeSynthesisOptions({ extra: { temperature: Number.NaN } })
    ).toThrow(/TTS_INVALID_ARGUMENT: extra\.temperature/);
    expect(() =>
      toNativeSynthesisOptions({
        extra: { nested: { a: 1 } } as unknown as Record<string, string>,
      })
    ).toThrow(/TTS_INVALID_ARGUMENT/);
  });

  it('toNativeSynthesisOptions forwards phonemeCodepoints and tokens', () => {
    expect(
      toNativeSynthesisOptions({
        sid: 0,
        phonemeCodepoints: [[116, 601, 100]],
      })
    ).toEqual({
      sid: 0,
      phonemeCodepoints: [[116, 601, 100]],
    });
    expect(
      toNativeSynthesisOptions({
        tokens: [['ð', 'ə']],
      })
    ).toEqual({
      tokens: [['ð', 'ə']],
    });
  });
});
