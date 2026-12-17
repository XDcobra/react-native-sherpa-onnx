jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializePunctuation: jest.fn(),
    destroyPunctuation: jest.fn(),
    punctuateOfflineTextBuffers: jest.fn(),
    startPunctuationOfflineLivePipeline: jest.fn(),
    stopStreamingPipeline: jest.fn(),
    flushStreamingPipeline: jest.fn(),
    resetStreamingPipeline: jest.fn(),
    getStreamingPipelineStatus: jest.fn(),
  },
}));

jest.mock('../../detect', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/punctuation-offline'),
    }
  )
);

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
  createEmptyOfflineTextBuffer: jest.fn(),
  getOfflineTextBufferTextSlice: jest.fn(),
  getPipelineTextBufferInfo: jest.fn(),
  releasePipelineTextBuffer: jest.fn(),
}));

jest.mock('../../textbuffer/ids', () => ({
  ...jest.requireActual('../../textbuffer/ids'),
  resolveOfflineTextBufferId: jest.fn((value: unknown) => String(value)),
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
}));

const mockCreateStreamingPipelineCompletionPromise = jest.fn();
jest.mock('../../audiobuffer/streamingPipelineCompletion', () => ({
  createStreamingPipelineCompletionPromise: (pipelineId: string) =>
    mockCreateStreamingPipelineCompletionPromise(pipelineId),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createPunctuation } from '../offline';
import type { PunctuationPipelineHandle } from '../streamingTypes';

describe('offline punctuation live overload', () => {
  const mockNative = SherpaOnnx as unknown as {
    initializePunctuation: jest.Mock;
    destroyPunctuation: jest.Mock;
    startPunctuationOfflineLivePipeline: jest.Mock;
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

    mockNative.initializePunctuation.mockResolvedValue({
      success: true,
      detectedModels: [],
      modelType: 'ct_transformer',
    });
    mockNative.destroyPunctuation.mockResolvedValue(null);
    mockNative.startPunctuationOfflineLivePipeline.mockResolvedValue({
      pipelineId: 'punc_pipe_1',
    });
    mockNative.stopStreamingPipeline.mockResolvedValue(undefined);
    mockNative.flushStreamingPipeline.mockResolvedValue(undefined);
    mockNative.resetStreamingPipeline.mockResolvedValue(undefined);
    mockNative.getStreamingPipelineStatus.mockResolvedValue({
      pipelineId: 'punc_pipe_1',
      isRunning: true,
      chunksProcessed: 2,
      unitsRead: 40,
      unitsWritten: 42,
      error: null,
    });

    mockAttachSegmentationEngine.mockResolvedValue({ engineId: 'seg_txt_1' });
    mockGetSegmentationEngineInfo.mockResolvedValue({
      engineId: 'seg_txt_1',
      segmentBufferId: 'seg_live_txt_1',
    });
    mockDetachSegmentationEngine.mockResolvedValue(undefined);

    mockSubscribeLiveTextBufferEvents.mockImplementation(() => jest.fn());
  });

  it('LP-1 starts live offline punctuation with attached segmentation context', async () => {
    const punc = await createPunctuation({
      modelSource: { kind: 'fs', path: '/models/punctuation-offline' },
    });

    const handle = (await punc.punctuate('txt_live_in_1', 'txt_live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
    })) as unknown as PunctuationPipelineHandle;

    expect(mockAttachSegmentationEngine).toHaveBeenCalledWith('txt_live_in_1', {
      policy: { evaluator: 'text_synthetic_auto' },
    });
    expect(mockGetSegmentationEngineInfo).toHaveBeenCalledWith('seg_txt_1');
    expect(mockNative.startPunctuationOfflineLivePipeline).toHaveBeenCalledWith(
      expect.stringMatching(/^punc_off_/),
      'txt_live_in_1',
      'txt_live_out_1',
      {
        attachedSegmentationEngineId: 'seg_txt_1',
        segmentLiveBufferId: 'seg_live_txt_1',
        textInputNormalization: 'none',
      }
    );
    expect(handle.pipelineId).toBe('punc_pipe_1');
  });

  it('LP-2 throws when segmentation policy is missing', async () => {
    const punc = await createPunctuation({
      modelSource: { kind: 'fs', path: '/models/punctuation-offline' },
    });

    await expect(
      punc.punctuate('txt_live_in_1', 'txt_live_out_1', {
        segmentation: undefined,
      })
    ).rejects.toThrow('PIPELINE_OFFLINE_SEGMENTATION_REQUIRED');
  });

  it('LP-3 rejects speech-domain policy for punctuation live overload', async () => {
    const punc = await createPunctuation({
      modelSource: { kind: 'fs', path: '/models/punctuation-offline' },
    });

    await expect(
      punc.punctuate('txt_live_in_1', 'txt_live_out_1', {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'speech_energy_silence' },
        },
      })
    ).rejects.toThrow('PIPELINE_OFFLINE_SEGMENTATION_REQUIRED');
  });

  it('LP-4 rejects text_punctuation_assisted policy without punctuationInstanceId', async () => {
    const punc = await createPunctuation({
      modelSource: { kind: 'fs', path: '/models/punctuation-offline' },
    });

    await expect(
      punc.punctuate('txt_live_in_1', 'txt_live_out_1', {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'text_punctuation_assisted' },
        },
      } as never)
    ).rejects.toThrow('punctuationInstanceId');
  });

  it('LP-5 rejects mixed offline/live arguments', async () => {
    const punc = await createPunctuation({
      modelSource: { kind: 'fs', path: '/models/punctuation-offline' },
    });

    await expect(
      punc.punctuate('txt_off_1', 'txt_live_out_1', {
        segmentation: {
          mode: 'auto',
          policy: { evaluator: 'text_synthetic_auto' },
        },
      } as never)
    ).rejects.toThrow('PUNCTUATION_INVALID_ARGUMENT');
  });

  it('LP-6 handle.flush delegates to native flush', async () => {
    const punc = await createPunctuation({
      modelSource: { kind: 'fs', path: '/models/punctuation-offline' },
    });
    const handle = (await punc.punctuate('txt_live_in_1', 'txt_live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
    })) as unknown as PunctuationPipelineHandle;

    await handle.flush();
    expect(mockNative.flushStreamingPipeline).toHaveBeenCalledWith(
      'punc_pipe_1'
    );
  });

  it('LP-7 handle.stop delegates to native stop', async () => {
    const punc = await createPunctuation({
      modelSource: { kind: 'fs', path: '/models/punctuation-offline' },
    });
    const handle = (await punc.punctuate('txt_live_in_1', 'txt_live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
    })) as unknown as PunctuationPipelineHandle;

    const stopping = handle.stop();
    completionResolve?.({ reason: 'stopped' });
    await stopping;
    expect(mockNative.stopStreamingPipeline).toHaveBeenCalledWith(
      'punc_pipe_1'
    );
  });

  it('LP-8 forwards committed text segments to onSegment callback and unsubscribes on completion', async () => {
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
        text: 'Hello, world.',
        source: 'stt_stream',
        segmentIndex: 0,
      })
      .mockResolvedValueOnce({
        text: 'Bye.',
        source: 'stt_stream',
        segmentIndex: 1,
      });

    const onSegment = jest.fn();
    const punc = await createPunctuation({
      modelSource: { kind: 'fs', path: '/models/punctuation-offline' },
    });
    const handle = (await punc.punctuate('txt_live_in_1', 'txt_live_out_1', {
      segmentation: {
        mode: 'auto',
        policy: { evaluator: 'text_synthetic_auto' },
      },
      onSegment,
    })) as unknown as PunctuationPipelineHandle;

    onSegmentCb?.({
      liveBufferId: 'txt_live_out_1',
      segmentIndex: 0,
      totalSegments: 1,
      utf16Length: 13,
      source: 'stt_stream',
    });
    onSegmentCb?.({
      liveBufferId: 'txt_live_out_1',
      segmentIndex: 1,
      totalSegments: 2,
      utf16Length: 4,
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
