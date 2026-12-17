jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeStt: jest.fn(),
    destroyStt: jest.fn(),
    transcribe: jest.fn(),
    populateOfflineTextBufferIfEmpty: jest.fn(),
    startSttOfflineLivePipeline: jest.fn(),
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
        modelDir: '/models/stt',
        assetName: 'model.onnx',
      })),
      dir: jest.fn(async () => '/models/stt'),
    }
  )
);

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

const mockSubscribeLiveTextBufferEvents = jest.fn();
const mockReadLiveTextSegment = jest.fn();
const mockLiveTextNotifyToTextSegment = jest.fn(
  (_event: unknown, segment: { text: string }) => ({
    domain: 'text',
    text: segment.text,
  })
);
jest.mock('../../textbuffer', () => ({
  subscribeLiveTextBufferEvents: (...args: unknown[]) =>
    mockSubscribeLiveTextBufferEvents(...args),
  readLiveTextSegment: (...args: unknown[]) => mockReadLiveTextSegment(...args),
  getOfflineTextBufferTextSlice: jest.fn(),
  getPipelineTextBufferInfo: jest.fn(),
  releasePipelineTextBuffer: jest.fn(),
}));

jest.mock('../../textbuffer/ids', () => ({
  ...jest.requireActual('../../textbuffer/ids'),
  resolvePipelineTextBufferId: jest.fn((value: unknown) => String(value)),
}));

jest.mock('../../textbuffer/liveTextSegment', () => ({
  ...jest.requireActual('../../textbuffer/liveTextSegment'),
  liveTextNotifyToTextSegment: (event: unknown, segment: { text: string }) =>
    mockLiveTextNotifyToTextSegment(event, segment),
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
  createSegmentLinkMap: jest.fn(),
  addSegmentLink: jest.fn(),
}));

const mockCreateStreamingPipelineCompletionPromise = jest.fn();
jest.mock('../../audiobuffer/streamingPipelineCompletion', () => ({
  createStreamingPipelineCompletionPromise: (pipelineId: string) =>
    mockCreateStreamingPipelineCompletionPromise(pipelineId),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createStt } from '../index';
import type { SttPipelineHandle } from '../streamingTypes';

describe('stt live offline overload', () => {
  const mockNative = SherpaOnnx as unknown as {
    initializeStt: jest.Mock;
    destroyStt: jest.Mock;
    startSttOfflineLivePipeline: jest.Mock;
    stopStreamingPipeline: jest.Mock;
    flushStreamingPipeline: jest.Mock;
    resetStreamingPipeline: jest.Mock;
    getStreamingPipelineStatus: jest.Mock;
  };

  let completionResolve: ((value: unknown) => void) | undefined;
  let completionReject: ((reason?: unknown) => void) | undefined;

  beforeEach(() => {
    jest.clearAllMocks();

    completionResolve = undefined;
    completionReject = undefined;
    mockCreateStreamingPipelineCompletionPromise.mockImplementation(
      () =>
        new Promise((resolve, reject) => {
          completionResolve = resolve;
          completionReject = reject;
        })
    );

    mockNative.initializeStt.mockResolvedValue({
      success: true,
      detectedModels: [],
    });
    mockNative.destroyStt.mockResolvedValue(null);
    mockNative.startSttOfflineLivePipeline.mockResolvedValue({
      pipelineId: 'pipe_1',
    });
    mockNative.stopStreamingPipeline.mockResolvedValue(undefined);
    mockNative.flushStreamingPipeline.mockResolvedValue(undefined);
    mockNative.resetStreamingPipeline.mockResolvedValue(undefined);
    mockNative.getStreamingPipelineStatus.mockResolvedValue({
      pipelineId: 'pipe_1',
      isRunning: true,
      chunksProcessed: 3,
      unitsRead: 3200,
      unitsWritten: 8,
      error: null,
    });

    mockAttachSegmentationEngine.mockResolvedValue({ engineId: 'seg_1' });
    mockGetSegmentationEngineInfo.mockResolvedValue({
      engineId: 'seg_1',
      segmentBufferId: 'seg_live_1',
    });
    mockDetachSegmentationEngine.mockResolvedValue(undefined);

    mockSubscribeLiveTextBufferEvents.mockImplementation(() => jest.fn());
  });

  it('L-1 starts live offline pipeline with attached segmentation context', async () => {
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });

    const handle = (await stt.transcribe('live_audio_1', 'txt_live_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'speech_energy_silence' },
      },
    })) as unknown as SttPipelineHandle;

    expect(mockAttachSegmentationEngine).toHaveBeenCalledWith('live_audio_1', {
      policy: { evaluator: 'speech_energy_silence' },
    });
    expect(mockGetSegmentationEngineInfo).toHaveBeenCalledWith('seg_1');
    expect(mockNative.startSttOfflineLivePipeline).toHaveBeenCalledWith(
      expect.stringMatching(/^stt_/),
      'live_audio_1',
      'txt_live_1',
      {
        attachedSegmentationEngineId: 'seg_1',
        segmentLiveBufferId: 'seg_live_1',
      }
    );
    expect(handle.pipelineId).toBe('pipe_1');
  });

  it('L-2 throws when segmentation policy is missing', async () => {
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });

    await expect(
      stt.transcribe('live_audio_1', 'txt_live_1', {
        segmentation: undefined,
      })
    ).rejects.toThrow('PIPELINE_OFFLINE_SEGMENTATION_REQUIRED');
  });

  it('L-3 rejects segmentation.mode off for live overload', async () => {
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });

    await expect(
      stt.transcribe('live_audio_1', 'txt_live_1', {
        segmentation: {
          mode: 'off',
          policy: { evaluator: 'speech_energy_silence' },
        },
      })
    ).rejects.toThrow('PIPELINE_OFFLINE_SEGMENTATION_REQUIRED');
  });

  it('L-4 rejects text-domain policy for speech live overload', async () => {
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });

    await expect(
      stt.transcribe('live_audio_1', 'txt_live_1', {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'text_synthetic_auto' },
        },
      })
    ).rejects.toThrow('PIPELINE_OFFLINE_SEGMENTATION_REQUIRED');
  });

  it('L-5 rejects mixed offline/live arguments', async () => {
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });

    await expect(
      stt.transcribe('off_audio_1', 'txt_live_1', {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'speech_energy_silence' },
        },
      } as never)
    ).rejects.toThrow('STT_INVALID_ARGUMENT');
  });

  it('L-6 handle.flush delegates to native flush', async () => {
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });
    const handle = (await stt.transcribe('live_audio_1', 'txt_live_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'speech_energy_silence' },
      },
    })) as unknown as SttPipelineHandle;

    await handle.flush();
    expect(mockNative.flushStreamingPipeline).toHaveBeenCalledWith('pipe_1');
  });

  it('L-7 handle.stop delegates to native stop', async () => {
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });
    const handle = (await stt.transcribe('live_audio_1', 'txt_live_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'speech_energy_silence' },
      },
    })) as unknown as SttPipelineHandle;

    const stopping = handle.stop();
    completionResolve?.({ reason: 'stopped' });
    await stopping;
    expect(mockNative.stopStreamingPipeline).toHaveBeenCalledWith('pipe_1');
  });

  it('L-7b detaches the attached segmentation engine on natural completion and on a failed stop', async () => {
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });
    const start = async () =>
      (await stt.transcribe('live_audio_1', 'txt_live_1', {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'speech_energy_silence' },
        },
      })) as unknown as SttPipelineHandle;

    const finished = await start();
    mockDetachSegmentationEngine.mockClear();
    completionResolve?.({ pipelineId: 'pipe_1', reason: 'completed' });
    await finished.completed;
    expect(mockDetachSegmentationEngine).toHaveBeenCalledTimes(1);
    expect(mockDetachSegmentationEngine).toHaveBeenCalledWith('seg_1', {
      flushFinal: true,
    });

    const failing = await start();
    mockDetachSegmentationEngine.mockClear();
    mockNative.stopStreamingPipeline.mockRejectedValueOnce(
      new Error('no stop')
    );
    await expect(failing.stop()).rejects.toThrow('no stop');
    expect(mockDetachSegmentationEngine).toHaveBeenCalledTimes(1);
    expect(mockDetachSegmentationEngine).toHaveBeenCalledWith('seg_1', {
      flushFinal: false,
    });
  });

  it('L-8 forwards committed text segments to onSegment callback and unsubscribes on completion', async () => {
    const unsubscribe = jest.fn();
    let onSegmentCb: ((event: unknown) => void) | undefined;
    mockSubscribeLiveTextBufferEvents.mockImplementation(
      (
        _bufferId: unknown,
        callbacks: { onSegment?: (event: unknown) => void }
      ) => {
        onSegmentCb = callbacks.onSegment;
        return unsubscribe;
      }
    );
    mockReadLiveTextSegment
      .mockResolvedValueOnce({
        text: 'hello',
        source: 'stt_stream',
        segmentIndex: 0,
      })
      .mockResolvedValueOnce({
        text: 'world',
        source: 'stt_stream',
        segmentIndex: 1,
      });

    const onSegment = jest.fn();
    const stt = await createStt({
      modelSource: { kind: 'fs', path: '/models/stt' },
    });
    const handle = (await stt.transcribe('live_audio_1', 'txt_live_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'speech_energy_silence' },
      },
      onSegment,
    })) as unknown as SttPipelineHandle;

    onSegmentCb?.({
      liveBufferId: 'txt_live_1',
      segmentIndex: 0,
      totalSegments: 1,
      utf16Length: 5,
      source: 'stt_stream',
    });
    onSegmentCb?.({
      liveBufferId: 'txt_live_1',
      segmentIndex: 1,
      totalSegments: 2,
      utf16Length: 5,
      source: 'stt_stream',
    });
    await Promise.resolve();
    await Promise.resolve();

    expect(onSegment).toHaveBeenCalledTimes(2);

    completionResolve?.({ reason: 'completed' });
    await handle.completed;

    expect(unsubscribe).toHaveBeenCalledTimes(1);
    expect(completionReject).toBeDefined();
  });
});
