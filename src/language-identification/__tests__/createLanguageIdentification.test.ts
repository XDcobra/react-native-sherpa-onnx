jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeLanguageId: jest.fn(),
    identifyLanguageOffline: jest.fn(),
    destroyLanguageId: jest.fn(),
    detectLanguageIdModel: jest.fn(),
    getCustomModelPathRequirements: jest.fn(async () => ({
      category: 'languageId',
      modelType: 'whisper',
      fields: [
        { key: 'encoder', required: true, description: 'Whisper encoder' },
        { key: 'decoder', required: true, description: 'Whisper decoder' },
      ],
    })),
    validateCustomModelPaths: jest.fn(async () => ({
      ok: true,
      category: 'languageId',
      modelType: 'whisper',
      errors: [],
      missingRequired: [],
      unknownFields: [],
      fields: {},
    })),
  },
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      detect: jest.fn(async () => ({
        modelDir: '/models/whisper-tiny',
        assetName: 'sherpa-onnx-whisper-tiny',
      })),
      dir: jest.fn(async (source: any) => {
        if (typeof source === 'string') return source;
        return source.path ?? '/resolved/path';
      }),
      files: jest.fn(async (map: Record<string, any>) => {
        const out: Record<string, string> = {};
        for (const [k, v] of Object.entries(map)) {
          out[k] = v.path ?? `/resolved/${k}`;
        }
        return out;
      }),
    }
  )
);

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createLanguageId } from '../index';
import { LanguageIdErrorCode } from '../types';

describe('createLanguageId', () => {
  beforeEach(() => {
    jest.clearAllMocks();
  });

  it('initializes engine successfully using auto modelSource', async () => {
    (SherpaOnnx.detectLanguageIdModel as jest.Mock).mockResolvedValue({
      success: true,
      modelType: 'whisper',
      quantization: 'int8',
      paths: {
        encoder: '/models/whisper-tiny/tiny-encoder.int8.onnx',
        decoder: '/models/whisper-tiny/tiny-decoder.int8.onnx',
      },
      detectedModels: [{ type: 'whisper', modelDir: '/models/whisper-tiny' }],
    });

    (SherpaOnnx.initializeLanguageId as jest.Mock).mockResolvedValue({
      success: true,
    });

    const engine = await createLanguageId({
      modelSource: { kind: 'fs', path: '/models/whisper-tiny' },
      quantization: 'int8',
      numThreads: 2,
      provider: 'cpu',
      tailPaddings: 500,
      debug: false,
    });

    expect(engine.instanceId).toMatch(/^lang_id_[a-z0-9]+_\d+$/);
    expect(SherpaOnnx.initializeLanguageId).toHaveBeenCalledWith(
      engine.instanceId,
      {
        initMode: 'auto',
        modelDir: '/models/whisper-tiny',
        modelType: 'auto',
        quantization: 'int8',
        numThreads: 2,
        provider: 'cpu',
        tailPaddings: 500,
        debug: false,
      }
    );
  });

  it('initializes engine successfully using customConfig', async () => {
    (SherpaOnnx.initializeLanguageId as jest.Mock).mockResolvedValue({
      success: true,
    });

    const engine = await createLanguageId({
      customConfig: {
        encoder: { kind: 'fs', path: '/custom/encoder.onnx' },
        decoder: { kind: 'fs', path: '/custom/decoder.onnx' },
      },
      numThreads: 4,
    });

    expect(engine.instanceId).toBeDefined();
    expect(SherpaOnnx.initializeLanguageId).toHaveBeenCalledWith(
      engine.instanceId,
      {
        initMode: 'custom',
        modelType: 'whisper',
        modelPaths: {
          encoder: '/custom/encoder.onnx',
          decoder: '/custom/decoder.onnx',
        },
        numThreads: 4,
      }
    );
  });

  it('rejects if neither modelSource nor customConfig is provided', async () => {
    await expect(createLanguageId({} as any)).rejects.toThrow(
      LanguageIdErrorCode.INVALID_ARGUMENT
    );
  });

  it('rejects if both modelSource and customConfig are provided', async () => {
    await expect(
      createLanguageId({
        modelSource: { kind: 'fs', path: '/models/whisper' },
        customConfig: {
          encoder: { kind: 'fs', path: '/e.onnx' },
          decoder: { kind: 'fs', path: '/d.onnx' },
        },
      } as any)
    ).rejects.toThrow(LanguageIdErrorCode.INVALID_ARGUMENT);
  });

  it('does not detect in JS: the native init detects the model in one call', async () => {
    (SherpaOnnx.initializeLanguageId as jest.Mock).mockResolvedValue({
      success: true,
    });
    await createLanguageId({
      modelSource: { kind: 'fs', path: '/models/whisper-tiny' },
    });
    expect(SherpaOnnx.detectLanguageIdModel).not.toHaveBeenCalled();
  });

  it('rejects if native initialization fails', async () => {
    (SherpaOnnx.detectLanguageIdModel as jest.Mock).mockResolvedValue({
      success: true,
      paths: {
        encoder: '/e.onnx',
        decoder: '/d.onnx',
      },
    });

    (SherpaOnnx.initializeLanguageId as jest.Mock).mockResolvedValue({
      success: false,
      error: 'Failed to allocate ONNX session',
    });

    await expect(
      createLanguageId({
        modelSource: { kind: 'fs', path: '/models/whisper' },
      })
    ).rejects.toThrow(LanguageIdErrorCode.INIT_FAILED);
  });

  describe('identify (oneshot)', () => {
    let engine: any;

    beforeEach(async () => {
      (SherpaOnnx.detectLanguageIdModel as jest.Mock).mockResolvedValue({
        success: true,
        paths: { encoder: '/e.onnx', decoder: '/d.onnx' },
      });
      (SherpaOnnx.initializeLanguageId as jest.Mock).mockResolvedValue({
        success: true,
      });

      engine = await createLanguageId({
        modelSource: { kind: 'fs', path: '/models/whisper' },
      });
    });

    it('evaluates language from offline audio buffer ID', async () => {
      (SherpaOnnx.identifyLanguageOffline as jest.Mock).mockResolvedValue({
        lang: 'de',
        audioDurationUs: 4_500_000,
        elapsedMs: 85,
      });

      const res = await engine.identify(
        'off_11111111-1111-1111-1111-111111111111'
      );

      expect(SherpaOnnx.identifyLanguageOffline).toHaveBeenCalledWith(
        engine.instanceId,
        'off_11111111-1111-1111-1111-111111111111',
        null,
        null
      );
      expect(res).toEqual({
        lang: 'de',
        audioDurationUs: 4_500_000,
        elapsedMs: 85,
      });
    });

    it('evaluates language from OfflineAudioBufferRef object', async () => {
      (SherpaOnnx.identifyLanguageOffline as jest.Mock).mockResolvedValue({
        lang: 'en',
        audioDurationUs: 2_100_000,
        elapsedMs: 40,
      });

      const bufferRef = {
        bufferId: 'off_22222222-2222-2222-2222-222222222222',
        info: {
          bufferId: 'off_22222222-2222-2222-2222-222222222222',
          kind: 'offlineAudioBuffer',
        },
      };

      const res = await engine.identify(bufferRef);

      expect(SherpaOnnx.identifyLanguageOffline).toHaveBeenCalledWith(
        engine.instanceId,
        'off_22222222-2222-2222-2222-222222222222',
        null,
        null
      );
      expect(res.lang).toBe('en');
    });

    it('throws when audio buffer is invalid or not an offline buffer', async () => {
      await expect(engine.identify(null as any)).rejects.toThrow(
        LanguageIdErrorCode.INVALID_ARGUMENT
      );
      await expect(
        engine.identify('live_33333333-3333-3333-3333-333333333333' as any)
      ).rejects.toThrow(LanguageIdErrorCode.INVALID_ARGUMENT);
      await expect(engine.identify('' as any)).rejects.toThrow(
        LanguageIdErrorCode.INVALID_ARGUMENT
      );
    });

    it('passes an id of any form to the native preflight, which names its kind and existence', async () => {
      await engine.identify(
        'txt_off_44444444-4444-4444-4444-444444444444' as any
      );
      expect(SherpaOnnx.identifyLanguageOffline).toHaveBeenCalledWith(
        engine.instanceId,
        'txt_off_44444444-4444-4444-4444-444444444444',
        null,
        null
      );
    });

    it('unloads native resources on destroy and prevents subsequent identify calls', async () => {
      (SherpaOnnx.destroyLanguageId as jest.Mock).mockResolvedValue(undefined);

      await engine.destroy();

      expect(SherpaOnnx.destroyLanguageId).toHaveBeenCalledWith(
        engine.instanceId
      );

      await expect(
        engine.identify('off_11111111-1111-1111-1111-111111111111')
      ).rejects.toThrow(LanguageIdErrorCode.DESTROYED);
    });

    it('destroy is idempotent', async () => {
      (SherpaOnnx.destroyLanguageId as jest.Mock).mockResolvedValue(undefined);

      await engine.destroy();
      await engine.destroy();

      expect(SherpaOnnx.destroyLanguageId).toHaveBeenCalledTimes(1);
    });
  });
});
