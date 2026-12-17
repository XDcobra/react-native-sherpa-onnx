jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment/model.onnx' },
    }),
    // The native init answers hasModel from what it was given (a model folder or paths).
    initializeAlignment: jest.fn(
      async (
        instanceId: string,
        options: { modelDir?: string; modelPaths?: object }
      ) => ({
        instanceId,
        hasModel: Boolean(options?.modelDir || options?.modelPaths),
      })
    ),
    destroyAlignment: jest.fn().mockResolvedValue(undefined),
    alignOfflineTextToAudio: jest.fn().mockResolvedValue({
      outputSegmentBufferId: 'seg_out',
      segmentsWritten: 3,
    }),
  },
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'off_audio',
}));

jest.mock('../../audiobuffer/offlineRunId', () => ({
  resolveOfflineRunAudioBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'off_audio',
}));

jest.mock('../../textbuffer/ids', () => ({
  ...jest.requireActual('../../textbuffer/ids'),
  resolvePipelineTextBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'txt_off',
}));

jest.mock('../../segmentbuffer', () => ({
  getOfflineSegmentBufferSegments: jest.fn(),
}));

jest.mock('../../segmentbuffer/ids', () => ({
  ...jest.requireActual('../../segmentbuffer/ids'),
  resolveOfflineSegmentBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'seg_off',
}));

jest.mock('../../utils', () => ({
  resolveBundledAssetPath: jest.fn().mockResolvedValue('/resolved/alignment'),
}));

jest.mock('../../detect', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn().mockResolvedValue('/resolved/alignment'),
    }
  )
);

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createAlignment } from '../engine';

const MODEL = {
  modelSource: { kind: 'fs', path: '/models/alignment' },
} as const;

describe('AlignmentEngine rows 1/2/3/5 parity', () => {
  const native = SherpaOnnx as unknown as {
    initializeAlignment: jest.Mock;
    alignOfflineTextToAudio: jest.Mock;
  };
  const segmentBuffer = jest.requireMock('../../segmentbuffer') as {
    getOfflineSegmentBufferSegments: jest.Mock;
  };

  beforeEach(() => {
    jest.clearAllMocks();
    segmentBuffer.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        segmentId: 'seg_anchor_0',
        kind: 'speech',
        startSample: 0,
        endSample: 3200,
        sampleRate: 16000,
        startMs: 0,
        endMs: 200,
      },
    ]);
  });

  it('routes proportional mode unchanged', async () => {
    const engine = await createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'proportional',
      granularity: 'word',
      language: 'en',
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      engine.instanceId,
      'txt_off',
      'off_audio',
      'seg_out',
      'proportional',
      'word',
      { language: 'en' }
    );

    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        fraction: 0,
        currentSegmentDurationUs: 0,
      })
    );

    const progressCallOrder = onProgress.mock.invocationCallOrder[0];
    const nativeCallOrder =
      native.alignOfflineTextToAudio.mock.invocationCallOrder[0];
    expect(progressCallOrder).toBeDefined();
    expect(nativeCallOrder).toBeDefined();
    expect(progressCallOrder!).toBeLessThan(nativeCallOrder!);
  });

  it('routes estimated mode unchanged', async () => {
    const engine = await createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'estimated',
      granularity: 'sentence',
      chunks: {
        sampleRate: 16000,
        segmentSampleCounts: [3.2, -2, 7.1],
      },
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      engine.instanceId,
      'txt_off',
      'off_audio',
      'seg_out',
      'estimated',
      'sentence',
      {
        segmentSampleCounts: [3, 0, 7],
        chunks: {
          sampleRate: 16000,
          segmentSampleCounts: [3, 0, 7],
        },
      }
    );

    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        fraction: 0,
        currentSegmentDurationUs: 0,
      })
    );

    const progressCallOrder = onProgress.mock.invocationCallOrder[0];
    const nativeCallOrder =
      native.alignOfflineTextToAudio.mock.invocationCallOrder[0];
    expect(progressCallOrder).toBeDefined();
    expect(nativeCallOrder).toBeDefined();
    expect(progressCallOrder!).toBeLessThan(nativeCallOrder!);
  });

  it('routes accurate mode without segmentation unchanged', async () => {
    const engine = await createAlignment({ model: MODEL });
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'accurate',
      granularity: 'character',
      language: 'en',
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      engine.instanceId,
      'txt_off',
      'off_audio',
      'seg_out',
      'accurate',
      'character',
      { language: 'en' }
    );

    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        fraction: 0,
        currentSegmentDurationUs: 0,
      })
    );

    const progressCallOrder = onProgress.mock.invocationCallOrder[0];
    const nativeCallOrder =
      native.alignOfflineTextToAudio.mock.invocationCallOrder[0];
    expect(progressCallOrder).toBeDefined();
    expect(nativeCallOrder).toBeDefined();
    expect(progressCallOrder!).toBeLessThan(nativeCallOrder!);
  });

  it('creates the engine with the model, provider and thread count', async () => {
    const engine = await createAlignment({
      model: { ...MODEL, provider: 'nnapi', numThreads: 2 },
    });

    expect(native.initializeAlignment).toHaveBeenCalledWith(engine.instanceId, {
      initMode: 'auto',
      modelDir: '/models/alignment',
      provider: 'nnapi',
      numThreads: 2,
    });
    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'accurate',
      granularity: 'word',
    });
    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      engine.instanceId,
      'txt_off',
      'off_audio',
      'seg_out',
      'accurate',
      'word',
      {}
    );
  });

  it('routes vad mode unchanged', async () => {
    const engine = await createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'vad',
      granularity: 'word',
      segmentation: {
        source: 'vad',
        segmentBuffer: 'seg_anchor',
      },
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      engine.instanceId,
      'txt_off',
      'off_audio',
      'seg_out',
      'vad',
      'word',
      { segmentationBufferId: 'seg_anchor' }
    );

    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        fraction: 0,
        currentSegmentDurationUs: 0,
      })
    );

    const progressCallOrder = onProgress.mock.invocationCallOrder[0];
    const nativeCallOrder =
      native.alignOfflineTextToAudio.mock.invocationCallOrder[0];
    expect(progressCallOrder).toBeDefined();
    expect(nativeCallOrder).toBeDefined();
    expect(progressCallOrder!).toBeLessThan(nativeCallOrder!);
  });

  it('reports the provider of the model on the engine, none without a model', async () => {
    native.initializeAlignment.mockResolvedValueOnce({
      instanceId: 'x',
      hasModel: true,
      executionProvider: 'coreml',
      providerAttempts: [
        { provider: 'coreml', outcome: 'created', durationMs: 12 },
      ],
    });
    const withModel = await createAlignment({ model: MODEL });
    expect(withModel.executionProvider).toBe('coreml');
    expect(withModel.providerAttempts).toEqual([
      { provider: 'coreml', outcome: 'created', durationMs: 12 },
    ]);

    const withoutModel = await createAlignment();
    expect(withoutModel.executionProvider).toBeUndefined();
    expect(withoutModel.providerAttempts).toEqual([]);
  });

  it('does not emit progress for vad when there are no speech anchors', async () => {
    const engine = await createAlignment();
    const onProgress = jest.fn();

    segmentBuffer.getOfflineSegmentBufferSegments.mockResolvedValueOnce([]);

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
        mode: 'vad',
        granularity: 'word',
        segmentation: {
          source: 'vad',
          segmentBuffer: 'seg_anchor',
        },
        onProgress,
      })
    ).resolves.toEqual({
      outputSegmentBufferId: 'seg_out',
      segmentsWritten: 0,
    });

    expect(onProgress).not.toHaveBeenCalled();
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('does not pass onProgress into native options payload', async () => {
    const engine = await createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'proportional',
      granularity: 'word',
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      engine.instanceId,
      'txt_off',
      'off_audio',
      'seg_out',
      'proportional',
      'word',
      {}
    );
  });
});
