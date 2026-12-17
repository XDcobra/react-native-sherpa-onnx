type MockProgressListener = (event: Record<string, unknown>) => void;
const mockProgressListeners: MockProgressListener[] = [];
const mockProgressRemove = jest.fn();

jest.mock('react-native', () => ({
  NativeEventEmitter: jest.fn().mockImplementation(() => ({
    addListener: (eventName: string, handler: MockProgressListener) => {
      if (eventName === 'separationProgress') {
        mockProgressListeners.push(handler);
      }
      return { remove: mockProgressRemove };
    },
  })),
  NativeModules: { SherpaOnnx: {} },
}));

jest.mock('../../audiobuffer/streamingPipelineCompletion', () => ({
  createStreamingPipelineCompletionPromise: jest.fn(() =>
    Promise.resolve({ pipelineId: 'pipe_1', reason: 'completed' })
  ),
}));

jest.mock('../../segment', () => ({
  attachSegmentationEngine: jest.fn().mockResolvedValue({ engineId: 'seg_1' }),
  getSegmentationEngineInfo: jest
    .fn()
    .mockResolvedValue({ engineId: 'seg_1', segmentBufferId: 'seg_live_1' }),
  detachSegmentationEngine: jest.fn(),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeSeparation: jest.fn(),
    destroySeparation: jest.fn(),
    separateOfflineAudioBuffers: jest.fn(),
    populateOfflineAudioBufferIfEmpty: jest.fn(),
    getSeparationSampleRate: jest.fn(),
    getSeparationNumStems: jest.fn(),
    startSeparationOfflineLivePipeline: jest.fn(),
    stopStreamingPipeline: jest.fn(),
    flushStreamingPipeline: jest.fn(),
    resetStreamingPipeline: jest.fn(),
    getStreamingPipelineStatus: jest.fn(),
  },
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      detect: jest.fn(async () => ({
        modelDir: '/models/separation',
        assetName: 'model.onnx',
      })),
      dir: jest.fn(async () => '/models/separation'),
    }
  )
);

jest.mock('../../model-languages', () => ({
  publicLanguageHintsFromNative: jest.fn(() => []),
}));

jest.mock('../../model-languages/resolvePublicLanguageHints', () => ({
  ...jest.requireActual('../../model-languages/resolvePublicLanguageHints'),
  readPublicLanguageRows: jest.fn(() => []),
}));

jest.mock('../../audiobuffer', () => ({
  getPipelineAudioBufferInfo: jest.fn(),
  releasePipelineAudioBuffer: jest.fn(),
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

jest.mock('../../audiobuffer/offlineRunId', () => ({
  resolveOfflineRunAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

jest.mock('../orchestrate', () => ({
  runOfflineSeparationDirect: jest.fn(),
  runOfflineSeparationPipeline: jest.fn(),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import {
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from '../../audiobuffer';
import { createSeparation } from '../index';
import {
  runOfflineSeparationDirect,
  runOfflineSeparationPipeline,
} from '../orchestrate';
import { SeparationErrorCode } from '../customConfig';

describe('createSeparation', () => {
  const native = SherpaOnnx as unknown as {
    initializeSeparation: jest.Mock;
    destroySeparation: jest.Mock;
    separateOfflineAudioBuffers: jest.Mock;
    populateOfflineAudioBufferIfEmpty: jest.Mock;
    getSeparationSampleRate: jest.Mock;
    getSeparationNumStems: jest.Mock;
    startSeparationOfflineLivePipeline: jest.Mock;
  };

  beforeEach(() => {
    jest.clearAllMocks();
    native.initializeSeparation.mockResolvedValue({
      success: true,
      detectedModels: [],
      modelType: 'uvr',
      sampleRate: 44100,
      numStems: 2,
    });
    native.destroySeparation.mockResolvedValue(null);
    native.separateOfflineAudioBuffers.mockResolvedValue(null);
    native.populateOfflineAudioBufferIfEmpty.mockResolvedValue(null);
    native.getSeparationSampleRate.mockResolvedValue(44100);
    native.getSeparationNumStems.mockResolvedValue(2);
    (getPipelineAudioBufferInfo as jest.Mock).mockResolvedValue({
      bufferId: 'off_input',
      kind: 'offlinePcmBuffer',
      state: 'immutable',
      sampleRate: 44100,
      channelCount: 1,
      numSamples: 44100,
      durationMs: 1000,
    });
    (runOfflineSeparationDirect as jest.Mock).mockResolvedValue(undefined);
    (releasePipelineAudioBuffer as jest.Mock).mockResolvedValue(undefined);
  });

  it('initializes native separation and returns an engine', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    expect(sep.instanceId).toMatch(/^separation_/);
    expect(native.initializeSeparation).toHaveBeenCalledWith(
      sep.instanceId,
      expect.objectContaining({
        initMode: 'auto',
        modelDir: '/models/separation',
        modelType: 'auto',
      })
    );
    await sep.destroy();
    expect(native.destroySeparation).toHaveBeenCalledWith(sep.instanceId);
  });

  it('throws when native init fails', async () => {
    native.initializeSeparation.mockResolvedValue({
      success: false,
      error: 'model not found',
      detectedModels: [],
    });

    await expect(
      createSeparation({
        modelSource: { kind: 'fs', path: '/models/missing' },
      })
    ).rejects.toThrow('Separation initialization failed: model not found');
  });

  it('uses direct batch path when segmentation is off', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    const result = await sep.separate('off_input', [
      'off_vocals',
      'off_accomp',
    ]);

    expect(result).toMatchObject({
      status: 'complete',
      totalSegments: 1,
      completedSegments: 1,
      skippedSegments: [],
    });
    expect(runOfflineSeparationDirect).toHaveBeenCalledWith(
      sep.instanceId,
      'off_input',
      ['off_vocals', 'off_accomp'],
      undefined
    );
    expect(runOfflineSeparationPipeline).not.toHaveBeenCalled();
    expect(native.populateOfflineAudioBufferIfEmpty).not.toHaveBeenCalled();
  });

  it('reports start and end progress of the direct batch path', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });
    const onProgress = jest.fn();

    await sep.separate('off_input', ['off_vocals', 'off_accomp'], {
      onProgress,
    });

    expect(onProgress).toHaveBeenCalledTimes(2);
    expect(onProgress.mock.calls[0]?.[0]).toMatchObject({
      currentSegment: 0,
      totalSegments: 1,
      fraction: 0,
    });
    expect(onProgress.mock.calls[1]?.[0]).toMatchObject({
      currentSegment: 1,
      totalSegments: 1,
      fraction: 1,
    });
  });

  it('forwards native chunk progress of the direct batch path', async () => {
    mockProgressListeners.length = 0;
    mockProgressRemove.mockClear();
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });
    const onProgress = jest.fn();
    (runOfflineSeparationDirect as jest.Mock).mockImplementationOnce(
      async (_id: string, _in: unknown, _outs: unknown, opId?: string) => {
        const emit = (done: number, total: number, operationId = opId) =>
          mockProgressListeners.forEach((l) =>
            l({ operationId, instanceId: sep.instanceId, done, total })
          );
        emit(1, 4, 'sep_other_run');
        emit(1, 4);
        emit(3, 4);
        emit(2, 4);
        emit(4, 4);
      }
    );

    await sep.separate('off_input', ['off_vocals', 'off_accomp'], {
      onProgress,
    });

    const calls = (runOfflineSeparationDirect as jest.Mock).mock.calls;
    expect(calls[calls.length - 1]?.[3]).toEqual(expect.any(String));
    const events = onProgress.mock.calls.map((c) => c[0]);
    // Chunk events stay below 1; only the final whole-run event reports 1.
    const fractions = events.map((e) => e.fraction);
    expect(fractions).toHaveLength(6);
    [0, 0.2475, 0.7425, 0.7425, 0.99, 1].forEach((f, i) =>
      expect(fractions[i]).toBeCloseTo(f, 10)
    );
    expect(fractions.slice(0, 5).every((f) => f < 1)).toBe(true);
    expect(events[1]).toMatchObject({ currentSegment: 1, totalSegments: 4 });
    // The final event keeps the chunk count of the pass.
    expect(events[5]).toMatchObject({ currentSegment: 4, totalSegments: 4 });
    expect(mockProgressRemove).toHaveBeenCalledTimes(1);
  });

  it('ignores errors thrown by onProgress in the direct batch path', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });
    const onProgress = jest.fn(() => {
      throw new Error('callback failed');
    });
    await expect(
      sep.separate('off_input', ['off_vocals', 'off_accomp'], { onProgress })
    ).resolves.toMatchObject({ status: 'complete' });
    expect(onProgress).toHaveBeenCalledTimes(2);
  });

  it('rejects before the direct batch call when signal is already aborted', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });
    const controller = new AbortController();
    controller.abort();

    await expect(
      sep.separate('off_input', ['off_vocals', 'off_accomp'], {
        signal: controller.signal,
      })
    ).rejects.toMatchObject({
      name: 'AbortError',
      code: 'ORCHESTRATION_CANCELLED',
    });
    expect(runOfflineSeparationDirect).not.toHaveBeenCalled();
  });

  it('runs segmented orchestration and populates caller-owned stem buffers', async () => {
    (runOfflineSeparationPipeline as jest.Mock).mockResolvedValue({
      status: 'complete',
      totalSegments: 2,
      completedSegments: 2,
      skippedSegments: [],
      processingTimeMs: 12,
      outputBuffers: [
        { bufferId: 'off_orchestrated_vocals' },
        { bufferId: 'off_orchestrated_accomp' },
      ],
    });

    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    const result = await sep.separate(
      'off_input',
      ['off_vocals', 'off_accomp'],
      {
        segmentation: { mode: 'auto' },
      }
    );

    expect(result.status).toBe('complete');
    expect(result.totalSegments).toBe(2);
    expect(runOfflineSeparationPipeline).toHaveBeenCalledWith(
      'off_input',
      sep.instanceId,
      ['off_vocals', 'off_accomp'],
      { segmentation: { mode: 'auto' } }
    );
    expect(native.populateOfflineAudioBufferIfEmpty).toHaveBeenCalledWith(
      'off_vocals',
      'off_orchestrated_vocals',
      undefined
    );
    expect(native.populateOfflineAudioBufferIfEmpty).toHaveBeenCalledWith(
      'off_accomp',
      'off_orchestrated_accomp',
      undefined
    );
    expect(releasePipelineAudioBuffer).toHaveBeenCalledWith(
      'off_orchestrated_vocals'
    );
    expect(releasePipelineAudioBuffer).toHaveBeenCalledWith(
      'off_orchestrated_accomp'
    );
    expect(runOfflineSeparationDirect).not.toHaveBeenCalled();
  });

  it('propagates partial orchestration status', async () => {
    (runOfflineSeparationPipeline as jest.Mock).mockResolvedValue({
      status: 'partial',
      totalSegments: 3,
      completedSegments: 1,
      skippedSegments: [],
      failedSegment: {
        segmentIndex: 1,
        segmentId: 'speech_1',
        error: 'boom',
        retryCount: 0,
      },
      processingTimeMs: 9,
      outputBuffers: [
        { bufferId: 'off_partial_v' },
        { bufferId: 'off_partial_a' },
      ],
    });

    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    const result = await sep.separate(
      'off_input',
      ['off_vocals', 'off_accomp'],
      { segmentation: { mode: 'auto' } }
    );

    expect(result.status).toBe('partial');
    expect(result.failedSegment?.segmentId).toBe('speech_1');
  });

  it('rejects segmented separation when input sample rate differs from model', async () => {
    (getPipelineAudioBufferInfo as jest.Mock).mockResolvedValue({
      bufferId: 'off_input',
      kind: 'offlinePcmBuffer',
      state: 'immutable',
      sampleRate: 16000,
      channelCount: 1,
      numSamples: 16000,
      durationMs: 1000,
    });

    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    await expect(
      sep.separate('off_input', ['off_vocals', 'off_accomp'], {
        segmentation: { mode: 'auto' },
      })
    ).rejects.toThrow(
      `${SeparationErrorCode.INVALID_ARGUMENT}: Input sample rate (16000 Hz) must match separation model sample rate (44100 Hz) when using segmentation.`
    );
    expect(runOfflineSeparationPipeline).not.toHaveBeenCalled();
  });

  it('validates output buffer count against numStems', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    await expect(sep.separate('off_input', ['off_vocals'])).rejects.toThrow(
      `${SeparationErrorCode.INVALID_ARGUMENT}: separate() expects 2 output buffers, got 1`
    );
    expect(runOfflineSeparationDirect).not.toHaveBeenCalled();
    expect(runOfflineSeparationPipeline).not.toHaveBeenCalled();
  });

  it('treats empty offline outputs as offline path (not live overload)', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    await expect(sep.separate('off_input', [])).rejects.toThrow(
      `${SeparationErrorCode.INVALID_ARGUMENT}: separate() expects 2 output buffers, got 0`
    );
    expect(native.startSeparationOfflineLivePipeline).not.toHaveBeenCalled();
    expect(runOfflineSeparationDirect).not.toHaveBeenCalled();
  });

  it('rejects mixed live/offline output arrays before native', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    await expect(
      sep.separate(
        'off_input',
        ['off_vocals', 'live_87654321-4321-4321-4321-210987654321'],
        {
          segmentation: {
            mode: 'auto',
            policy: { evaluator: 'continuous_frames' },
          },
        } as any
      )
    ).rejects.toThrow(
      'SEPARATION_INVALID_ARGUMENT: separate() overload mismatch'
    );

    expect(native.startSeparationOfflineLivePipeline).not.toHaveBeenCalled();
    expect(runOfflineSeparationDirect).not.toHaveBeenCalled();
  });

  it('routes live separate() to startSeparationOfflineLivePipeline', async () => {
    native.startSeparationOfflineLivePipeline.mockResolvedValue({
      pipelineId: 'live_offline_sep_1',
    });

    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });

    const handle = await sep.separate(
      'live_12345678-1234-1234-1234-123456789012',
      [
        'live_87654321-4321-4321-4321-210987654321',
        'live_11111111-2222-3333-4444-555555555555',
      ],
      {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'continuous_frames', checkpointIntervalMs: 500 },
        },
      }
    );

    expect(
      (
        handle as unknown as import('../streamingTypes').SeparationPipelineHandle
      ).pipelineId
    ).toBe('live_offline_sep_1');
    expect(native.startSeparationOfflineLivePipeline).toHaveBeenCalled();
    expect(runOfflineSeparationDirect).not.toHaveBeenCalled();
    expect(runOfflineSeparationPipeline).not.toHaveBeenCalled();
  });

  it('guards methods after destroy', async () => {
    const sep = await createSeparation({
      modelSource: { kind: 'fs', path: '/models/separation' },
    });
    await sep.destroy();

    await expect(sep.getSampleRate()).rejects.toThrow(/has been destroyed/);
    await expect(
      sep.separate('off_input', ['off_vocals', 'off_accomp'])
    ).rejects.toThrow(/has been destroyed/);
  });
});
