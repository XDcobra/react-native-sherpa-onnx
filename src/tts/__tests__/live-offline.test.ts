jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeTts: jest.fn(),
    destroyTts: jest.fn(),
    startTtsOfflineLivePipeline: jest.fn(),
    stopStreamingPipeline: jest.fn(),
    flushStreamingPipeline: jest.fn(),
    resetStreamingPipeline: jest.fn(),
    getStreamingPipelineStatus: jest.fn(),
  },
}));

jest.mock('../../detect', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      detect: jest.fn(async () => ({
        modelDir: '/models/tts',
        assetName: 'model.onnx',
      })),
      dir: jest.fn(async () => '/models/tts'),
    }
  )
);

const mockSubscribeLiveAudioBufferEvents = jest.fn();
jest.mock('../../audiobuffer', () => ({
  subscribeLiveAudioBufferEvents: (...args: unknown[]) =>
    mockSubscribeLiveAudioBufferEvents(...args),
  releasePipelineAudioBuffer: jest.fn(),
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((value: unknown) =>
    typeof value === 'string' ? value : (value as { bufferId: string }).bufferId
  ),
}));

jest.mock('../../audiobuffer/offlineRunId', () => ({
  resolveOfflineRunAudioBufferId: jest.fn((value: unknown) =>
    typeof value === 'string' ? value : (value as { bufferId: string }).bufferId
  ),
}));

jest.mock('../../textbuffer/ids', () => ({
  ...jest.requireActual('../../textbuffer/ids'),
  resolvePipelineTextBufferId: jest.fn((value: unknown) => String(value)),
}));

const mockAttachSegmentationEngine = jest.fn();
const mockGetSegmentationEngineInfo = jest.fn();
const mockDetachSegmentationEngine = jest.fn();
jest.mock('../../segment', () => ({
  attachSegmentationEngine: (...args: unknown[]) =>
    mockAttachSegmentationEngine(...args),
  getSegmentationEngineInfo: (...args: unknown[]) =>
    mockGetSegmentationEngineInfo(...args),
  detachSegmentationEngine: (...args: unknown[]) =>
    mockDetachSegmentationEngine(...args),
}));

const mockCreateStreamingPipelineCompletionPromise = jest.fn();
jest.mock('../../audiobuffer/streamingPipelineCompletion', () => ({
  createStreamingPipelineCompletionPromise: (pipelineId: string) =>
    mockCreateStreamingPipelineCompletionPromise(pipelineId),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createTts, type TtsPipelineHandle } from '../index';

describe('tts live offline overload', () => {
  const mockNative = SherpaOnnx as unknown as {
    initializeTts: jest.Mock;
    destroyTts: jest.Mock;
    startTtsOfflineLivePipeline: jest.Mock;
    stopStreamingPipeline: jest.Mock;
    flushStreamingPipeline: jest.Mock;
    resetStreamingPipeline: jest.Mock;
    getStreamingPipelineStatus: jest.Mock;
  };

  let completionResolve: ((value: unknown) => void) | undefined;

  beforeEach(() => {
    jest.clearAllMocks();
    completionResolve = undefined;
    mockCreateStreamingPipelineCompletionPromise.mockImplementation(
      () =>
        new Promise((resolve) => {
          completionResolve = resolve;
        })
    );

    mockNative.initializeTts.mockResolvedValue({
      success: true,
      detectedModels: [],
    });
    mockNative.destroyTts.mockResolvedValue(undefined);
    mockNative.startTtsOfflineLivePipeline.mockResolvedValue({
      pipelineId: 'tts_pipe_1',
    });
    mockNative.stopStreamingPipeline.mockResolvedValue(undefined);
    mockNative.flushStreamingPipeline.mockResolvedValue(undefined);
    mockNative.resetStreamingPipeline.mockResolvedValue(undefined);
    mockNative.getStreamingPipelineStatus.mockResolvedValue({
      pipelineId: 'tts_pipe_1',
      isRunning: true,
      chunksProcessed: 2,
      unitsRead: 20,
      unitsWritten: 6400,
      error: null,
    });

    mockAttachSegmentationEngine.mockResolvedValue({ engineId: 'seg_txt_1' });
    mockGetSegmentationEngineInfo.mockResolvedValue({
      engineId: 'seg_txt_1',
      domain: 'text',
      segmentBufferId: 'seg_live_txt_1',
    });
    mockDetachSegmentationEngine.mockResolvedValue(undefined);
    mockSubscribeLiveAudioBufferEvents.mockImplementation(() => jest.fn());
  });

  it('starts live offline pipeline and forwards options', async () => {
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });

    const handle = (await tts.synthesize('txt_live_in_1', 'live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
      sid: 5,
      speed: 1.2,
    })) as unknown as TtsPipelineHandle;

    expect(mockNative.startTtsOfflineLivePipeline).toHaveBeenCalledWith(
      expect.stringMatching(/^tts_/),
      'txt_live_in_1',
      'live_out_1',
      expect.objectContaining({
        attachedSegmentationEngineId: 'seg_txt_1',
        segmentLiveBufferId: 'seg_live_txt_1',
        sid: 5,
        speed: 1.2,
      })
    );
    expect(handle.pipelineId).toBe('tts_pipe_1');
  });

  it('does not pass segmentLiveBufferId when text segmentation has no seg_live mirror', async () => {
    mockGetSegmentationEngineInfo.mockResolvedValue({
      engineId: 'seg_txt_1',
      domain: 'text',
      segmentBufferId: undefined,
    });

    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });

    await tts.synthesize('txt_live_in_1', 'live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
    });

    const opts = mockNative.startTtsOfflineLivePipeline.mock.calls[0][3] as {
      attachedSegmentationEngineId: string;
      segmentLiveBufferId?: string;
    };
    expect(opts.segmentLiveBufferId).toBeUndefined();
    expect(opts.attachedSegmentationEngineId).toBe('seg_txt_1');
  });

  it('forwards numSteps and silenceScale on live options', async () => {
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/supertonic' },
      modelType: 'supertonic',
    });

    await tts.synthesize('txt_live_in_1', 'live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
      sid: 0,
      speed: 1,
      numSteps: 10,
      silenceScale: 0.3,
    });

    const opts = mockNative.startTtsOfflineLivePipeline.mock.calls[0][3] as {
      numSteps?: number;
      silenceScale?: number;
    };
    expect(opts.numSteps).toBe(10);
    expect(opts.silenceScale).toBe(0.3);
  });

  it('forwards phonemeCodepoints and tokens on live options', async () => {
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/vits' },
      modelType: 'vits',
    });

    await tts.synthesize('txt_live_in_1', 'live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
      phonemeCodepoints: [[116, 601]],
    });

    const opts = mockNative.startTtsOfflineLivePipeline.mock.calls[0][3] as {
      phonemeCodepoints?: number[][];
    };
    expect(opts.phonemeCodepoints).toEqual([[116, 601]]);
  });

  it('rejects numSteps on unsupported live model types', async () => {
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/vits' },
      modelType: 'vits',
    });

    await expect(
      tts.synthesize('txt_live_in_1', 'live_out_1', {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'text_synthetic_auto' },
        },
        numSteps: 8,
      })
    ).rejects.toThrow(/TTS_NUM_STEPS_UNSUPPORTED/);
    expect(mockNative.startTtsOfflineLivePipeline).not.toHaveBeenCalled();
  });

  it('rejects missing segmentation policy', async () => {
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    await expect(
      tts.synthesize('txt_live_in_1', 'live_out_1', {
        segmentation: undefined,
      } as never)
    ).rejects.toThrow('PIPELINE_OFFLINE_SEGMENTATION_REQUIRED');
  });

  it('maps voiceClone to native bridge fields', async () => {
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });

    await tts.synthesize('txt_live_in_1', 'live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
      voiceClone: {
        kind: 'zipvoice',
        referenceAudio: 'off_ref_audio_1',
        referenceText: 'sample ref',
      },
    } as never);

    expect(mockNative.startTtsOfflineLivePipeline).toHaveBeenCalledWith(
      expect.any(String),
      expect.any(String),
      expect.any(String),
      expect.objectContaining({
        referenceAudioBufferId: 'off_ref_audio_1',
        referenceText: 'sample ref',
      })
    );
  });

  it('delegates lifecycle methods through handle', async () => {
    const tts = await createTts({
      modelSource: { kind: 'fs', path: '/models/tts' },
    });
    const handle = (await tts.synthesize('txt_live_in_1', 'live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
    })) as unknown as TtsPipelineHandle;

    await handle.flush();
    const stopping = handle.stop();
    completionResolve?.({ reason: 'stopped' });
    await stopping;
    await handle.completed;

    expect(mockNative.flushStreamingPipeline).toHaveBeenCalledWith(
      'tts_pipe_1'
    );
    expect(mockNative.stopStreamingPipeline).toHaveBeenCalledWith('tts_pipe_1');
  });
});
