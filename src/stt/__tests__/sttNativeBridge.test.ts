import {
  buildStreamingSttInitBridgeOptions,
  buildSttInitBridgeOptions,
} from '../sttNativeBridge';

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/whisper'),
      file: jest.fn(async (source: { path: string }) => source.path),
      files: jest.fn(async (config: Record<string, { path: string }>) =>
        Object.fromEntries(Object.entries(config).map(([k, v]) => [k, v.path]))
      ),
    }
  )
);

jest.mock('../customConfig', () => ({
  resolveSttCustomConfigPaths: jest.fn(async () => ({
    encoder: '/enc.onnx',
    decoder: '/dec.onnx',
    joiner: '/join.onnx',
    tokens: '/tokens.txt',
  })),
}));

jest.mock('../streamingCustomConfig', () => ({
  resolveStreamingSttCustomConfigPaths: jest.fn(async () => ({
    encoder: '/enc.onnx',
    decoder: '/dec.onnx',
    joiner: '/join.onnx',
    tokens: '/tokens.txt',
  })),
}));

describe('sttNativeBridge', () => {
  it('buildSttInitBridgeOptions maps auto STT options to bridge map', async () => {
    const bridge = await buildSttInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/whisper' },
      modelType: 'whisper',
      quantization: 'int8',
      debug: true,
      modelOptions: { whisper: { language: 'en', task: 'transcribe' } },
    });
    expect(bridge).toEqual({
      initMode: 'auto',
      modelDir: '/models/whisper',
      modelType: 'whisper',
      quantization: 'int8',
      debug: true,
      modelOptions: { whisper: { language: 'en', task: 'transcribe' } },
    });
  });

  it('buildSttInitBridgeOptions maps modelingUnit and resolves bpeVocab to a path', async () => {
    const bridge = await buildSttInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/zipformer-en' },
      modelType: 'transducer',
      hotwordsFile: { kind: 'fs', path: '/data/hotwords.txt' },
      modelingUnit: 'bpe',
      bpeVocab: { kind: 'fs', path: '/models/zipformer-en/bpe.vocab' },
    });
    expect(bridge).toMatchObject({
      initMode: 'auto',
      hotwordsFile: '/data/hotwords.txt',
      modelingUnit: 'bpe',
      bpeVocab: '/models/zipformer-en/bpe.vocab',
    });
  });

  it('buildSttInitBridgeOptions omits modelingUnit and bpeVocab when not set', async () => {
    const bridge = await buildSttInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/zipformer-en' },
      modelType: 'transducer',
    });
    expect(bridge).not.toHaveProperty('modelingUnit');
    expect(bridge).not.toHaveProperty('bpeVocab');
  });

  it('buildSttInitBridgeOptions passes modelingUnit and bpeVocab for custom init', async () => {
    const bridge = await buildSttInitBridgeOptions({
      initMode: 'custom',
      modelType: 'transducer',
      customConfig: {
        encoder: { kind: 'fs', path: '/enc.onnx' },
        decoder: { kind: 'fs', path: '/dec.onnx' },
        joiner: { kind: 'fs', path: '/join.onnx' },
        tokens: { kind: 'fs', path: '/tokens.txt' },
      },
      modelingUnit: 'cjkchar+bpe',
      bpeVocab: { kind: 'fs', path: '/bpe.vocab' },
    });
    expect(bridge.initMode).toBe('custom');
    expect(bridge.modelingUnit).toBe('cjkchar+bpe');
    expect(bridge.bpeVocab).toBe('/bpe.vocab');
  });

  it('buildSttInitBridgeOptions maps custom STT options to modelPaths', async () => {
    const bridge = await buildSttInitBridgeOptions({
      initMode: 'custom',
      modelType: 'transducer',
      customConfig: {
        encoder: { kind: 'fs', path: '/enc.onnx' },
        decoder: { kind: 'fs', path: '/dec.onnx' },
        joiner: { kind: 'fs', path: '/join.onnx' },
        tokens: { kind: 'fs', path: '/tokens.txt' },
      },
    });
    expect(bridge.initMode).toBe('custom');
    expect(bridge.modelDir).toBeUndefined();
    expect(bridge.modelPaths).toEqual({
      encoder: '/enc.onnx',
      decoder: '/dec.onnx',
      joiner: '/join.onnx',
      tokens: '/tokens.txt',
    });
    expect(bridge.modelType).toBe('transducer');
  });

  it('buildStreamingSttInitBridgeOptions maps custom streaming options to modelPaths', async () => {
    const bridge = await buildStreamingSttInitBridgeOptions(
      {
        initMode: 'custom',
        modelType: 'transducer',
        customConfig: {
          encoder: { kind: 'fs', path: '/enc.onnx' },
          decoder: { kind: 'fs', path: '/dec.onnx' },
          joiner: { kind: 'fs', path: '/join.onnx' },
          tokens: { kind: 'fs', path: '/tokens.txt' },
        },
      },
      'transducer'
    );
    expect(bridge.initMode).toBe('custom');
    expect(bridge.modelDir).toBeUndefined();
    expect(bridge.modelPaths).toEqual({
      encoder: '/enc.onnx',
      decoder: '/dec.onnx',
      joiner: '/join.onnx',
      tokens: '/tokens.txt',
    });
    expect(bridge.modelType).toBe('transducer');
  });

  it('buildStreamingSttInitBridgeOptions maps modelingUnit and resolves bpeVocab for auto init', async () => {
    const bridge = await buildStreamingSttInitBridgeOptions(
      {
        modelSource: { kind: 'fs', path: '/models/stream' },
        modelType: 'transducer',
        decodingMethod: 'modified_beam_search',
        hotwordsFile: { kind: 'fs', path: '/data/hotwords.txt' },
        modelingUnit: 'bpe',
        bpeVocab: { kind: 'fs', path: '/models/stream/bpe.vocab' },
      },
      'transducer'
    );
    expect(bridge).toMatchObject({
      initMode: 'auto',
      modelType: 'transducer',
      decodingMethod: 'modified_beam_search',
      hotwordsFile: '/data/hotwords.txt',
      modelingUnit: 'bpe',
      bpeVocab: '/models/stream/bpe.vocab',
    });
  });

  it('buildStreamingSttInitBridgeOptions resolves FileSource ruleFsts and ruleFars like offline STT', async () => {
    const bridge = await buildStreamingSttInitBridgeOptions(
      {
        modelSource: { kind: 'fs', path: '/models/stream' },
        modelType: 'transducer',
        ruleFsts: [
          { kind: 'fs', path: '/rules/a.fst' },
          { kind: 'fs', path: '/rules/b.fst' },
        ],
        ruleFars: { kind: 'fs', path: '/rules/c.far' },
      },
      'transducer'
    );
    expect(bridge).toMatchObject({
      ruleFsts: '/rules/a.fst,/rules/b.fst',
      ruleFars: '/rules/c.far',
    });
  });

  it('buildStreamingSttInitBridgeOptions forwards quantization for auto init only when set', async () => {
    const withQuantization = await buildStreamingSttInitBridgeOptions(
      {
        modelSource: { kind: 'fs', path: '/models/stream' },
        modelType: 'transducer',
        quantization: 'int8',
      },
      'transducer'
    );
    expect(withQuantization).toMatchObject({
      initMode: 'auto',
      quantization: 'int8',
    });
    const without = await buildStreamingSttInitBridgeOptions(
      {
        modelSource: { kind: 'fs', path: '/models/stream' },
        modelType: 'transducer',
      },
      'transducer'
    );
    expect(without).not.toHaveProperty('quantization');
  });

  it('buildStreamingSttInitBridgeOptions passes modelingUnit and bpeVocab for custom init', async () => {
    const bridge = await buildStreamingSttInitBridgeOptions(
      {
        initMode: 'custom',
        modelType: 'transducer',
        customConfig: {
          encoder: { kind: 'fs', path: '/enc.onnx' },
          decoder: { kind: 'fs', path: '/dec.onnx' },
          joiner: { kind: 'fs', path: '/join.onnx' },
          tokens: { kind: 'fs', path: '/tokens.txt' },
        },
        modelingUnit: 'cjkchar+bpe',
        bpeVocab: { kind: 'fs', path: '/bpe.vocab' },
      },
      'transducer'
    );
    expect(bridge.initMode).toBe('custom');
    expect(bridge.modelingUnit).toBe('cjkchar+bpe');
    expect(bridge.bpeVocab).toBe('/bpe.vocab');
  });

  it('buildStreamingSttInitBridgeOptions omits modelingUnit and bpeVocab when not set', async () => {
    const bridge = await buildStreamingSttInitBridgeOptions(
      {
        modelSource: { kind: 'fs', path: '/models/stream' },
        modelType: 'transducer',
      },
      'transducer'
    );
    expect(bridge).not.toHaveProperty('modelingUnit');
    expect(bridge).not.toHaveProperty('bpeVocab');
  });

  it('buildStreamingSttInitBridgeOptions flattens endpoint rules', async () => {
    const bridge = await buildStreamingSttInitBridgeOptions(
      {
        modelSource: { kind: 'fs', path: '/models/stream' },
        modelType: 'transducer',
        enableEndpoint: true,
        endpointConfig: {
          rule1: {
            mustContainNonSilence: false,
            minTrailingSilenceMs: 2400,
            minUtteranceLengthMs: 0,
          },
        },
      },
      'transducer'
    );
    expect(bridge.initMode).toBe('auto');
    expect(bridge.modelType).toBe('transducer');
    expect(bridge.enableEndpoint).toBe(true);
    expect(bridge.rule1MinTrailingSilenceMs).toBe(2400);
    expect(bridge.rule1MustContainNonSilence).toBe(false);
  });

  it.each(['hotwordsFile', 'ruleFsts', 'ruleFars'])(
    'rejects a string %s with STT_INVALID_ARGUMENT naming the option (offline and streaming)',
    async (key) => {
      const base = {
        modelSource: { kind: 'fs', path: '/models/m' },
        modelType: 'transducer',
        [key]: '/rules/a.fst',
      };
      for (const build of [
        buildSttInitBridgeOptions,
        buildStreamingSttInitBridgeOptions,
      ]) {
        await expect(
          (build as (o: unknown) => Promise<unknown>)(base)
        ).rejects.toMatchObject({
          code: 'STT_INVALID_ARGUMENT',
          message: expect.stringContaining(key),
        });
      }
    }
  );
});
