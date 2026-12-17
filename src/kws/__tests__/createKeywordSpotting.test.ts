jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeKws: jest.fn(),
    removeFileTree: jest.fn(),
    destroyKws: jest.fn(),
    startKwsPipeline: jest.fn(),
    getStreamingPipelineStatus: jest.fn(),
    stopStreamingPipeline: jest.fn(),
    flushStreamingPipeline: jest.fn(),
    resetStreamingPipeline: jest.fn(),
  },
}));

jest.mock('@dr.pogodin/react-native-fs', () => ({
  readFile: jest.fn(),
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(),
      file: jest.fn(),
    }
  )
);

jest.mock('../detectKwsModel', () => ({
  detectKwsModel: jest.fn(),
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn(() => 'audio_1'),
}));

jest.mock('../../textbuffer', () => ({
  subscribeLiveTextBufferEvents: jest.fn(() => () => {}),
}));

jest.mock('../../textbuffer/ids', () => ({
  ...jest.requireActual('../../textbuffer/ids'),
  resolvePipelineTextBufferId: jest.fn(() => 'text_1'),
}));

jest.mock('../../audiobuffer/streamingPipelineCompletion', () => ({
  createStreamingPipelineCompletionPromise: jest.fn(() =>
    Promise.resolve({ pipelineId: 'pipe_1', reason: 'stopped' })
  ),
}));

jest.mock('../customConfig', () => ({
  ...jest.requireActual('../customConfig'),
  resolveKwsCustomConfigPaths: jest.fn(),
}));

import { readFile } from '@dr.pogodin/react-native-fs';
import SherpaOnnx from '../../NativeSherpaOnnx';
import { createKws } from '../createKws';
import { resolveKwsCustomConfigPaths } from '../customConfig';
import { detectKwsModel } from '../detectKwsModel';

describe('createKws', () => {
  const native = SherpaOnnx as unknown as {
    initializeKws: jest.Mock;
    destroyKws: jest.Mock;
    startKwsPipeline: jest.Mock;
  };
  const readFileMock = readFile as unknown as jest.Mock;
  const resolveModel = jest.requireMock('../../detect/resolveModelInput')
    .resolveModes.dir as jest.Mock;
  const detect = detectKwsModel as jest.Mock;
  const resolveCustom = resolveKwsCustomConfigPaths as jest.Mock;

  beforeEach(() => {
    jest.clearAllMocks();
    resolveModel.mockResolvedValue('/models/kws');
    jest
      .requireMock('../../detect/resolveModelInput')
      .resolveModes.file.mockImplementation(
        async (source: { path: string }) => source.path
      );
    detect.mockResolvedValue({
      success: true,
      isStreaming: true,
      detectedModels: [],
      modelType: 'transducer',
      paths: {
        encoder: '/models/kws/encoder.onnx',
        decoder: '/models/kws/decoder.onnx',
        joiner: '/models/kws/joiner.onnx',
        tokens: '/models/kws/tokens.txt',
        keywords: '/models/kws/keywords.txt',
      },
    });
    resolveCustom.mockResolvedValue({
      encoder: '/custom/encoder.onnx',
      decoder: '/custom/decoder.onnx',
      joiner: '/custom/joiner.onnx',
      tokens: '/custom/tokens.txt',
      keywords: '/custom/keywords.txt',
    });
    native.initializeKws.mockResolvedValue({ success: true });
    native.destroyKws.mockResolvedValue(undefined);
    native.startKwsPipeline.mockResolvedValue({
      pipelineId: 'pipe_1',
    });
    readFileMock.mockResolvedValue('Y EH1 S T ER0 D EY2 @YESTERDAY\n');
  });

  it('rejects a detection failure with KWS_INIT_FAILED and empty attempts', async () => {
    detect.mockResolvedValue({ success: false, error: 'no encoder' });
    await expect(
      createKws({ modelSource: { kind: 'fs', path: '/archives/kws' } })
    ).rejects.toMatchObject({
      code: 'KWS_INIT_FAILED',
      userInfo: { attempts: [] },
    });
    expect(native.initializeKws).not.toHaveBeenCalled();
  });

  it('rejects an offline pack and a missing paths result with KWS_INIT_FAILED', async () => {
    detect.mockResolvedValueOnce({ success: true, isStreaming: false });
    await expect(
      createKws({ modelSource: { kind: 'fs', path: '/archives/kws' } })
    ).rejects.toMatchObject({
      code: 'KWS_INIT_FAILED',
      userInfo: { attempts: [] },
    });
    detect.mockResolvedValueOnce({ success: true, isStreaming: true });
    await expect(
      createKws({ modelSource: { kind: 'fs', path: '/archives/kws' } })
    ).rejects.toMatchObject({
      code: 'KWS_INIT_FAILED',
      userInfo: { attempts: [] },
    });
  });

  it('rejects a native success:false result with KWS_INIT_FAILED and its attempts', async () => {
    const attempts = [{ provider: 'cpu', outcome: 'failed' }];
    native.initializeKws.mockResolvedValue({
      success: false,
      error: 'boom',
      attempts,
    });
    await expect(
      createKws({ modelSource: { kind: 'fs', path: '/archives/kws' } })
    ).rejects.toMatchObject({ code: 'KWS_INIT_FAILED' });
  });

  it('detects paths, initializes defaults, and destroys idempotently', async () => {
    const engine = await createKws({
      modelSource: { kind: 'fs', path: '/archives/kws' },
    });

    expect(resolveModel).toHaveBeenCalledWith({
      kind: 'fs',
      path: '/archives/kws',
    });
    expect(detect).toHaveBeenCalledWith(
      { kind: 'fs', path: '/models/kws' },
      { quantization: undefined }
    );
    expect(resolveCustom).not.toHaveBeenCalled();
    expect(native.initializeKws).toHaveBeenCalledWith(engine.instanceId, {
      encoder: '/models/kws/encoder.onnx',
      decoder: '/models/kws/decoder.onnx',
      joiner: '/models/kws/joiner.onnx',
      tokens: '/models/kws/tokens.txt',
      keywords: '/models/kws/keywords.txt',
    });

    await engine.destroy();
    await engine.destroy();
    expect(native.destroyKws).toHaveBeenCalledTimes(1);
    expect(native.destroyKws).toHaveBeenCalledWith(engine.instanceId);
  });

  it('initializes from customConfig without folder detect', async () => {
    const fsPath = (path: string) => ({ kind: 'fs' as const, path });
    const engine = await createKws({
      initMode: 'custom',
      modelType: 'transducer',
      customConfig: {
        encoder: fsPath('/custom/encoder.onnx'),
        decoder: fsPath('/custom/decoder.onnx'),
        joiner: fsPath('/custom/joiner.onnx'),
        tokens: fsPath('/custom/tokens.txt'),
        keywords: fsPath('/custom/keywords.txt'),
      },
    });

    expect(resolveModel).not.toHaveBeenCalled();
    expect(detect).not.toHaveBeenCalled();
    expect(resolveCustom).toHaveBeenCalledWith(
      'transducer',
      expect.objectContaining({
        encoder: fsPath('/custom/encoder.onnx'),
      })
    );
    expect(native.initializeKws).toHaveBeenCalledWith(
      engine.instanceId,
      expect.objectContaining({
        encoder: '/custom/encoder.onnx',
        keywords: '/custom/keywords.txt',
      })
    );
  });

  it('rejects a keywordsPath that is not a FileSource with KWS_INVALID_ARGUMENT', async () => {
    await expect(
      createKws({
        modelSource: { kind: 'fs', path: '/models/kws' },
        keywordsPath: '/custom/keywords.txt' as never,
      })
    ).rejects.toMatchObject({ code: 'KWS_INVALID_ARGUMENT' });
    expect(native.initializeKws).not.toHaveBeenCalled();
  });

  it('rejects a missing keywords file with FILEIO_NOT_FOUND before the model is detected', async () => {
    const resolveFile = jest.requireMock('../../detect/resolveModelInput')
      .resolveModes.file as jest.Mock;
    resolveFile.mockRejectedValueOnce(
      Object.assign(new Error('Model file not found: /gone.txt'), {
        code: 'FILEIO_NOT_FOUND',
      })
    );
    await expect(
      createKws({
        modelSource: { kind: 'fs', path: '/models/kws' },
        keywordsPath: { kind: 'fs', path: '/gone.txt' },
      })
    ).rejects.toMatchObject({ code: 'FILEIO_NOT_FOUND' });
    expect(detect).not.toHaveBeenCalled();
    expect(resolveModel).not.toHaveBeenCalled();
    expect(native.initializeKws).not.toHaveBeenCalled();
  });

  it('deletes the temp copy of a contentUri keywords file after the read, also when it fails', async () => {
    const resolveFile = jest.requireMock('../../detect/resolveModelInput')
      .resolveModes.file as jest.Mock;
    const removeFileTreeMock = (
      SherpaOnnx as unknown as { removeFileTree: jest.Mock }
    ).removeFileTree;
    removeFileTreeMock.mockResolvedValue(undefined);
    resolveFile.mockResolvedValue('/tmp/model_file_1_keywords.txt');
    const source = { kind: 'contentUri', uri: 'content://x/keywords' } as const;

    await createKws({
      modelSource: { kind: 'fs', path: '/models/kws' },
      keywordsPath: source,
    });
    expect(removeFileTreeMock).toHaveBeenCalledWith(
      '/tmp/model_file_1_keywords.txt'
    );

    removeFileTreeMock.mockClear();
    readFileMock.mockRejectedValueOnce(new Error('read failed'));
    await expect(
      createKws({
        modelSource: { kind: 'fs', path: '/models/kws' },
        keywordsPath: source,
      })
    ).rejects.toMatchObject({ code: 'KWS_INIT_FAILED' });
    expect(removeFileTreeMock).toHaveBeenCalledTimes(1);

    removeFileTreeMock.mockClear();
    await createKws({
      modelSource: { kind: 'fs', path: '/models/kws' },
      keywordsPath: { kind: 'fs', path: '/custom/keywords.txt' },
    });
    expect(removeFileTreeMock).not.toHaveBeenCalled();
  });

  it('keeps pack keywords on init and applies keywordsPath via createStream', async () => {
    const engine = await createKws({
      modelSource: { kind: 'fs', path: '/models/kws' },
      keywordsPath: { kind: 'fs', path: '/custom/keywords.txt' },
      keywordsScore: 2.5,
      keywordsThreshold: 0.1,
      numTrailingBlanks: 3,
      maxActivePaths: 8,
      numThreads: 2,
      provider: 'cpu',
      debug: true,
      quantization: 'int8',
    });

    expect(readFileMock).toHaveBeenCalledWith('/custom/keywords.txt', 'utf8');
    // Pack keywords.txt only — never custom path (upstream EXIT on OOV).
    expect(native.initializeKws).toHaveBeenCalledWith(
      engine.instanceId,
      expect.objectContaining({
        keywords: '/models/kws/keywords.txt',
        keywordsScore: 2.5,
        keywordsThreshold: 0.1,
        numTrailingBlanks: 3,
        maxActivePaths: 8,
        numThreads: 2,
        provider: 'cpu',
        debug: true,
      })
    );

    await engine.spot(
      { bufferId: 'audio_1' } as never,
      {
        bufferId: 'text_1',
      } as never
    );
    expect(native.startKwsPipeline).toHaveBeenCalledWith(
      engine.instanceId,
      'audio_1',
      'text_1',
      undefined,
      'Y EH1 S T ER0 D EY2 @YESTERDAY'
    );
  });

  it('fails before native initialization when detection fails', async () => {
    detect.mockResolvedValue({
      success: false,
      isStreaming: false,
      detectedModels: [],
      error: 'keywords.txt missing',
    });

    await expect(
      createKws({
        modelSource: { kind: 'fs', path: '/models/broken' },
      })
    ).rejects.toThrow('keywords.txt missing');
    expect(native.initializeKws).not.toHaveBeenCalled();
  });

  it('fails when detection omits required paths', async () => {
    detect.mockResolvedValue({
      success: true,
      isStreaming: true,
      detectedModels: [],
      paths: { encoder: '/models/kws/encoder.onnx' },
    });

    await expect(
      createKws({
        modelSource: { kind: 'fs', path: '/models/kws' },
      })
    ).rejects.toThrow('missing required paths');
    expect(native.initializeKws).not.toHaveBeenCalled();
  });

  it('fails when detection is not streaming', async () => {
    detect.mockResolvedValue({
      success: true,
      isStreaming: false,
      detectedModels: [],
      paths: {
        encoder: '/models/kws/encoder.onnx',
        decoder: '/models/kws/decoder.onnx',
        joiner: '/models/kws/joiner.onnx',
        tokens: '/models/kws/tokens.txt',
        keywords: '/models/kws/keywords.txt',
      },
    });

    await expect(
      createKws({
        modelSource: { kind: 'fs', path: '/models/kws' },
      })
    ).rejects.toThrow('streaming (online) KWS pack');
    expect(native.initializeKws).not.toHaveBeenCalled();
  });

  it('surfaces structured native initialization errors', async () => {
    native.initializeKws.mockResolvedValue({
      success: false,
      error: 'invalid model metadata',
    });

    await expect(
      createKws({
        modelSource: { kind: 'fs', path: '/models/kws' },
      })
    ).rejects.toThrow(
      'Keyword spotting initialization failed: invalid model metadata'
    );
  });
});
