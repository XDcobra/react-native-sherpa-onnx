import SherpaOnnx from '../../NativeSherpaOnnx';
import { createStreamingDiarization } from '../streaming';

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectDiarizationModel: jest.fn(),
    initializeStreamingDiarization: jest.fn(),
    startStreamingDiarizationPipeline: jest.fn(),
    feedStreamingDiarization: jest.fn(),
    flushStreamingDiarization: jest.fn(),
    resetStreamingDiarization: jest.fn(),
    destroyStreamingDiarization: jest.fn(),
    stopStreamingPipeline: jest.fn(),
    flushStreamingPipeline: jest.fn(),
    resetStreamingPipeline: jest.fn(),
    getStreamingPipelineStatus: jest.fn(),
  },
}));

jest.mock('../../audiobuffer/streamingPipelineCompletion', () => ({
  createStreamingPipelineCompletionPromise: jest.fn(
    () => new Promise(() => {})
  ),
}));

jest.mock('../../detect/validateCustomModelPaths', () => {
  const helpers = jest.requireActual(
    '../../detect/customModelPathRequirements'
  );
  return {
    ...helpers,
    getCustomModelPathRequirements: jest.fn(async () => ({
      fields: [
        { key: 'model', required: true, kind: 'file' },
        { key: 'metadata', required: false, kind: 'file' },
      ],
    })),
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
      detect: jest.fn(async () => ({
        modelDir: '/models/sortformer',
        assetName: 'sortformer-streaming',
      })),
      dir: jest.fn(async (src: unknown) => {
        if (typeof src === 'object' && src && 'path' in src) {
          return (src as { path: string }).path;
        }
        return '/models/sortformer';
      }),
    }
  )
);

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((val: unknown) =>
    typeof val === 'object' && val && 'id' in val
      ? (val as { id: string }).id
      : String(val)
  ),
}));

jest.mock('../../segmentbuffer/ids', () => ({
  ...jest.requireActual('../../segmentbuffer/ids'),
  resolvePipelineSegmentBufferId: jest.fn((val: unknown) =>
    typeof val === 'object' && val && 'id' in val
      ? (val as { id: string }).id
      : String(val)
  ),
}));

describe('createStreamingDiarization', () => {
  beforeEach(() => {
    jest.clearAllMocks();
  });

  it('initializes in custom mode and exposes metadata-driven properties', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      sampleRate: 16000,
      maxSpeakers: 4,
      feedSamples: 160000,
      strideSamples: 158720,
      latencySeconds: 10.0,
    });

    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: {
        model: { kind: 'fs', path: '/tmp/model.onnx' },
        metadata: { kind: 'fs', path: '/tmp/metadata.json' },
      },
    });

    expect(engine.sampleRate).toBe(16000);
    expect(engine.maxSpeakers).toBe(4);
    expect(engine.feedSamples).toBe(160000);
    expect(engine.strideSamples).toBe(158720);
    expect(engine.latencyUs).toBe(10_000_000);

    expect(SherpaOnnx.initializeStreamingDiarization).toHaveBeenCalledWith(
      expect.stringMatching(/^diar_stream_/),
      expect.objectContaining({
        model: '/tmp/model.onnx',
        metadata: '/tmp/metadata.json',
      })
    );
  });

  it('forwards custom latency configuration (chunkLen, rightContext, fifoLen)', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      sampleRate: 16000,
      maxSpeakers: 4,
      feedSamples: 16640,
      strideSamples: 7680,
      latencySeconds: 1.04,
    });

    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: {
        model: { kind: 'fs', path: '/tmp/model.onnx' },
      },
      chunkLen: 6,
      rightContext: 7,
      fifoLen: 188,
    });

    expect(engine.feedSamples).toBe(16640);
    expect(engine.strideSamples).toBe(7680);
    expect(engine.latencyUs).toBe(1_040_000);

    expect(SherpaOnnx.initializeStreamingDiarization).toHaveBeenCalledWith(
      expect.stringMatching(/^diar_stream_/),
      expect.objectContaining({
        model: '/tmp/model.onnx',
        chunkLen: 6,
        rightContext: 7,
        fifoLen: 188,
      })
    );
  });

  it('forwards latencyPreset for pack metadata presets', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      sampleRate: 16000,
      maxSpeakers: 8,
      feedSamples: 486400,
      strideSamples: 435200,
      latencySeconds: 30.4,
    });

    await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: {
        model: { kind: 'fs', path: '/tmp/nemotron/model.onnx' },
        metadata: { kind: 'fs', path: '/tmp/nemotron/metadata.json' },
      },
      latencyPreset: 'offline',
    });

    expect(SherpaOnnx.initializeStreamingDiarization).toHaveBeenCalledWith(
      expect.stringMatching(/^diar_stream_/),
      expect.objectContaining({
        model: '/tmp/nemotron/model.onnx',
        metadata: '/tmp/nemotron/metadata.json',
        latencyPreset: 'offline',
      })
    );
  });

  it('starts streaming pipeline with zero-JS cursor-to-segment loop', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      sampleRate: 16000,
      maxSpeakers: 4,
    });
    (
      SherpaOnnx.startStreamingDiarizationPipeline as jest.Mock
    ).mockResolvedValue({
      pipelineId: 'diar_live_12345',
    });

    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: {
        model: { kind: 'fs', path: '/tmp/model.onnx' },
      },
    });

    const handle = await engine.startPipeline('live_mic_1', 'seg_live_1', {
      chunkSize: 4096,
    });

    expect(handle.pipelineId).toBe('diar_live_12345');
    expect(SherpaOnnx.startStreamingDiarizationPipeline).toHaveBeenCalledWith(
      engine.instanceId,
      'live_mic_1',
      'seg_live_1',
      { chunkSize: 4096 }
    );
  });

  it('rejects pipeline start with invalid buffer prefixes', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
    });

    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: {
        model: { kind: 'fs', path: '/tmp/model.onnx' },
      },
    });

    await expect(
      engine.startPipeline('off_audio_1', 'seg_live_1')
    ).rejects.toThrow(/Expected live audio buffer/);

    await expect(
      engine.startPipeline('live_mic_1', 'seg_off_1')
    ).rejects.toThrow(/Expected live segment buffer/);
  });

  it('handles manual feed and flush', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
    });
    (SherpaOnnx.feedStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      segments: [{ start: 0.1, end: 1.5, speaker: 0 }],
    });
    (SherpaOnnx.flushStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      segments: [{ start: 1.5, end: 2.0, speaker: 1 }],
    });

    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: {
        model: { kind: 'fs', path: '/tmp/model.onnx' },
      },
    });

    const fed = await engine.feed('off_audio_1');
    expect(fed).toEqual([{ startUs: 100_000, endUs: 1_500_000, speaker: 0 }]);

    const flushed = await engine.flush();
    expect(flushed).toEqual([
      { startUs: 1_500_000, endUs: 2_000_000, speaker: 1 },
    ]);
  });

  it('rejects a detected offline model before native initialization', async () => {
    (SherpaOnnx.detectDiarizationModel as jest.Mock).mockResolvedValueOnce({
      success: true,
      isStreaming: false,
      modelType: 'pyannote',
    });
    await expect(
      createStreamingDiarization({
        modelSource: { kind: 'fs', path: '/models/pyannote' },
      })
    ).rejects.toMatchObject({
      code: 'DIARIZATION_INVALID_ARGUMENT',
      message:
        'DIARIZATION_INVALID_ARGUMENT: model is incompatible with streaming; createStreamingDiarization needs a streaming model',
    });
    expect(SherpaOnnx.initializeStreamingDiarization).not.toHaveBeenCalled();
  });

  it('detects model and forwards quantization in auto mode', async () => {
    (SherpaOnnx.detectDiarizationModel as jest.Mock).mockResolvedValue({
      ok: true,
      selectedKind: 2,
      isStreaming: true,
      paths: {
        model: '/models/sortformer/model.int8.onnx',
        metadata: '/models/sortformer/metadata.json',
      },
      quantization: 'int8',
    });
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      sampleRate: 16000,
    });

    await createStreamingDiarization({
      modelSource: { kind: 'fs', path: '/models/sortformer' },
      quantization: 'int8',
    });

    expect(SherpaOnnx.detectDiarizationModel).toHaveBeenCalledWith(
      '/models/sortformer',
      'sortformer-streaming',
      'auto',
      'int8'
    );
    expect(SherpaOnnx.initializeStreamingDiarization).toHaveBeenCalledWith(
      expect.stringMatching(/^diar_stream_/),
      expect.objectContaining({
        model: '/models/sortformer/model.int8.onnx',
        metadata: '/models/sortformer/metadata.json',
      })
    );
  });

  it('feed and flush reject an aborted signal before the native call', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      sampleRate: 16000,
    });
    (SherpaOnnx.feedStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      segments: [{ start: 0, end: 1, speaker: 0 }],
    });
    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: {
        model: { kind: 'fs', path: '/tmp/model.onnx' },
      },
    } as never);
    const controller = new AbortController();

    await expect(
      engine.feed('off_chunk', { signal: controller.signal })
    ).resolves.toHaveLength(1);
    controller.abort();
    await expect(
      engine.feed('off_chunk', { signal: controller.signal })
    ).rejects.toMatchObject({
      name: 'AbortError',
      code: 'ORCHESTRATION_CANCELLED',
    });
    await expect(
      engine.flush({ signal: controller.signal })
    ).rejects.toMatchObject({ name: 'AbortError' });
    expect(SherpaOnnx.feedStreamingDiarization).toHaveBeenCalledTimes(1);
    expect(SherpaOnnx.flushStreamingDiarization).not.toHaveBeenCalled();
  });

  it('feed, flush and a destroyed engine reject with the module codes', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
    });
    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: {
        model: { kind: 'fs', path: '/tmp/model.onnx' },
      },
    });
    // Native's own code when it is one of the module's.
    (SherpaOnnx.feedStreamingDiarization as jest.Mock).mockResolvedValue({
      success: false,
      error: 'window failed',
      errorCode: 'DIARIZATION_INFERENCE_FAILED',
    });
    await expect(engine.feed('off_audio_1')).rejects.toMatchObject({
      code: 'DIARIZATION_INFERENCE_FAILED',
      message: 'DIARIZATION_INFERENCE_FAILED: window failed',
    });
    // No (or a foreign) code: the module's runtime code.
    (SherpaOnnx.flushStreamingDiarization as jest.Mock).mockResolvedValue({
      success: false,
      error: 'flush failed',
    });
    await expect(engine.flush()).rejects.toMatchObject({
      code: 'DIARIZATION_FAILED',
    });
    (SherpaOnnx.feedStreamingDiarization as jest.Mock).mockResolvedValue({
      success: false,
      error: 'gone',
      errorCode: 'DIARIZATION_INSTANCE_NOT_FOUND',
    });
    await expect(engine.feed('off_audio_1')).rejects.toMatchObject({
      code: 'DIARIZATION_INSTANCE_NOT_FOUND',
    });
    await engine.destroy();
    await expect(engine.feed('off_audio_1')).rejects.toMatchObject({
      code: 'DIARIZATION_DESTROYED',
    });
    await expect(engine.flush()).rejects.toMatchObject({
      code: 'DIARIZATION_DESTROYED',
    });
    await expect(
      engine.startPipeline('live_mic_1', 'seg_live_1')
    ).rejects.toMatchObject({ code: 'DIARIZATION_DESTROYED' });
  });

  it('an init that failed in a native result carries userInfo.attempts, and the provider on a provider failure', async () => {
    const attempts = [
      {
        provider: 'coreml',
        outcome: 'failed',
        reason: 'create_failed',
        durationMs: 5,
      },
    ];
    const config = {
      initMode: 'custom' as const,
      modelType: 'sortformer' as const,
      customConfig: { model: { kind: 'fs' as const, path: '/tmp/model.onnx' } },
    };
    (
      SherpaOnnx.initializeStreamingDiarization as jest.Mock
    ).mockResolvedValueOnce({
      success: false,
      error: 'init failed',
      errorCode: 'DIARIZATION_PROVIDER_FAILED',
      providerAttempts: attempts,
    });
    const providerFailure = await createStreamingDiarization(config).catch(
      (e) => e
    );
    expect(providerFailure.code).toBe('DIARIZATION_PROVIDER_FAILED');
    expect(providerFailure.userInfo).toMatchObject({
      provider: 'coreml',
      phase: 'init',
    });
    expect(providerFailure.userInfo.attempts).toHaveLength(1);
    (
      SherpaOnnx.initializeStreamingDiarization as jest.Mock
    ).mockResolvedValueOnce({
      success: false,
      error: 'bad model',
    });
    const initFailure = await createStreamingDiarization(config).catch(
      (e) => e
    );
    expect(initFailure.code).toBe('DIARIZATION_INIT_FAILED');
    expect(initFailure.userInfo).toEqual({ attempts: [] });
  });

  it('feed and flush provider failures carry userInfo.provider; other codes do not', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
      executionProvider: 'coreml',
    });
    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: { model: { kind: 'fs', path: '/tmp/model.onnx' } },
    });
    expect(engine.executionProvider).toBe('coreml');
    (SherpaOnnx.feedStreamingDiarization as jest.Mock).mockResolvedValue({
      success: false,
      error: 'window failed (execution provider coreml)',
      errorCode: 'DIARIZATION_PROVIDER_FAILED',
    });
    await expect(engine.feed('off_audio_1')).rejects.toMatchObject({
      code: 'DIARIZATION_PROVIDER_FAILED',
      userInfo: { provider: 'coreml' },
    });
    (SherpaOnnx.flushStreamingDiarization as jest.Mock).mockResolvedValue({
      success: false,
      error: 'flush failed (execution provider coreml)',
      errorCode: 'DIARIZATION_PROVIDER_FAILED',
    });
    await expect(engine.flush()).rejects.toMatchObject({
      code: 'DIARIZATION_PROVIDER_FAILED',
      userInfo: { provider: 'coreml' },
    });
    (SherpaOnnx.feedStreamingDiarization as jest.Mock).mockResolvedValue({
      success: false,
      error: 'gone',
      errorCode: 'DIARIZATION_INSTANCE_NOT_FOUND',
    });
    const err = await engine.feed('off_audio_1').catch((e: unknown) => e);
    expect(err).toMatchObject({ code: 'DIARIZATION_INSTANCE_NOT_FOUND' });
    expect((err as { userInfo?: unknown }).userInfo).toBeUndefined();
  });

  it('a failed native init rejects with a module code', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: false,
      error: 'bad model',
    });
    await expect(
      createStreamingDiarization({
        initMode: 'custom',
        modelType: 'sortformer',
        customConfig: { model: { kind: 'fs', path: '/tmp/model.onnx' } },
      })
    ).rejects.toMatchObject({ code: 'DIARIZATION_INIT_FAILED' });
  });

  it('invalid pipeline buffers reject with DIARIZATION_INVALID_ARGUMENT', async () => {
    (SherpaOnnx.initializeStreamingDiarization as jest.Mock).mockResolvedValue({
      success: true,
    });
    const engine = await createStreamingDiarization({
      initMode: 'custom',
      modelType: 'sortformer',
      customConfig: { model: { kind: 'fs', path: '/tmp/model.onnx' } },
    });
    await expect(
      engine.startPipeline('off_audio_1', 'seg_live_1')
    ).rejects.toMatchObject({ code: 'DIARIZATION_INVALID_ARGUMENT' });
  });
});
