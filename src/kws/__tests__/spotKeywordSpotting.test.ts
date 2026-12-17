jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeKws: jest.fn(),
    destroyKws: jest.fn(),
    startKwsPipeline: jest.fn(),
    stopStreamingPipeline: jest.fn(),
    flushStreamingPipeline: jest.fn(),
    resetStreamingPipeline: jest.fn(),
    getStreamingPipelineStatus: jest.fn(),
  },
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(),
    }
  )
);

jest.mock('../detectKwsModel', () => ({
  detectKwsModel: jest.fn(),
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((v) =>
    typeof v === 'string' ? v : v.bufferId
  ),
}));

jest.mock('../../textbuffer', () => ({
  subscribeLiveTextBufferEvents: jest.fn(),
  readLiveTextSegment: jest.fn(),
}));

jest.mock('../../textbuffer/ids', () => ({
  ...jest.requireActual('../../textbuffer/ids'),
  resolvePipelineTextBufferId: jest.fn((v) =>
    typeof v === 'string' ? v : v.bufferId
  ),
}));

jest.mock('../../audiobuffer/streamingPipelineCompletion', () => {
  const unsettled = () =>
    new Promise(() => {
      /* intentionally unsettled until test teardown */
    });
  return {
    createStreamingPipelineCompletionPromise: jest.fn(() => unsettled()),
  };
});

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createStreamingPipelineCompletionPromise } from '../../audiobuffer/streamingPipelineCompletion';
import {
  readLiveTextSegment,
  subscribeLiveTextBufferEvents,
} from '../../textbuffer';
import { createKws } from '../createKws';
import { detectKwsModel } from '../detectKwsModel';

describe('KwsEngine.spot', () => {
  const native = SherpaOnnx as unknown as {
    initializeKws: jest.Mock;
    destroyKws: jest.Mock;
    startKwsPipeline: jest.Mock;
    stopStreamingPipeline: jest.Mock;
    getStreamingPipelineStatus: jest.Mock;
  };
  const resolveModel = jest.requireMock('../../detect/resolveModelInput')
    .resolveModes.dir as jest.Mock;
  const detect = detectKwsModel as jest.Mock;
  const subscribe = subscribeLiveTextBufferEvents as jest.Mock;
  const readSegment = readLiveTextSegment as jest.Mock;

  beforeEach(() => {
    jest.clearAllMocks();
    resolveModel.mockResolvedValue('/models/kws');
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
    native.initializeKws.mockResolvedValue({ success: true });
    native.destroyKws.mockResolvedValue(undefined);
    native.startKwsPipeline.mockResolvedValue({
      pipelineId: 'pipe-1',
    });
    native.stopStreamingPipeline.mockResolvedValue(undefined);
    native.getStreamingPipelineStatus.mockResolvedValue({
      pipelineId: 'pipe-1',
      isRunning: false,
      chunksProcessed: 0,
      unitsRead: 0,
      unitsWritten: 0,
      error: null,
    });
    subscribe.mockReturnValue(jest.fn());
  });

  async function createEngine() {
    return createKws({
      modelSource: { kind: 'fs', path: '/models/kws' },
    });
  }

  it('starts the native pipeline and returns a streaming handle', async () => {
    const engine = await createEngine();
    const handle = await engine.spot('live_audio', 'live_text', {
      chunkSize: 3200,
      keywords: '你好',
    });

    expect(native.startKwsPipeline).toHaveBeenCalledWith(
      engine.instanceId,
      'live_audio',
      'live_text',
      3200,
      '你好'
    );
    expect(handle.pipelineId).toBe('pipe-1');
    expect(handle.instanceId).toBe(engine.instanceId);
  });

  it('rejects a second spot while a pipeline is running', async () => {
    native.getStreamingPipelineStatus.mockResolvedValue({
      pipelineId: 'pipe-1',
      isRunning: true,
      chunksProcessed: 1,
      unitsRead: 1,
      unitsWritten: 0,
      error: null,
    });
    const engine = await createEngine();
    await engine.spot('live_audio', 'live_text');

    await expect(engine.spot('live_audio2', 'live_text2')).rejects.toThrow(
      'already running'
    );
  });

  it('wires onKeyword via live text segment subscription', async () => {
    let onSegment: ((event: unknown) => void) | undefined;
    subscribe.mockImplementation((_id, callbacks) => {
      onSegment = callbacks.onSegment;
      return jest.fn();
    });
    const onKeyword = jest.fn();
    const engine = await createEngine();
    await engine.spot('live_audio', 'live_text', { onKeyword });

    expect(subscribe).toHaveBeenCalledWith(
      'live_text',
      expect.objectContaining({ onSegment: expect.any(Function) })
    );

    // The event only announces the segment; its content is read afterwards.
    readSegment.mockResolvedValue({
      domain: 'text',
      text: 'hi',
      tokens: ['h', 'i'],
      timestampsUs: [100_000, 200_000],
      meta: { source: 'kws_stream', keyword: 'hi', startUs: 50_000 },
    });
    onSegment?.({
      liveBufferId: 'live_text',
      segmentIndex: 0,
      totalSegments: 1,
      utf16Length: 2,
      source: 'kws_stream',
    });
    await new Promise((r) => setImmediate(r));

    expect(readSegment).toHaveBeenCalledWith(
      expect.objectContaining({ segmentIndex: 0 }),
      expect.objectContaining({ includeTokens: true, includeMeta: true })
    );
    expect(onKeyword).toHaveBeenCalledWith({
      keyword: 'hi',
      tokens: ['h', 'i'],
      timestampsUs: [100_000, 200_000],
      startUs: 50_000,
      segmentIndex: 0,
    });
  });

  it('ignores non-kws_stream segments for onKeyword', async () => {
    let onSegment: ((event: unknown) => void) | undefined;
    subscribe.mockImplementation((_id, callbacks) => {
      onSegment = callbacks.onSegment;
      return jest.fn();
    });
    const onKeyword = jest.fn();
    const engine = await createEngine();
    await engine.spot('live_audio', 'live_text', { onKeyword });

    readSegment.mockResolvedValue({
      domain: 'text',
      text: 'hello from stt',
      meta: { source: 'stt_stream' },
    });
    onSegment?.({
      liveBufferId: 'live_text',
      segmentIndex: 0,
      totalSegments: 1,
      utf16Length: 14,
      source: 'stt_stream',
    });
    await new Promise((r) => setImmediate(r));

    expect(readSegment).toHaveBeenCalledTimes(1);
    expect(onKeyword).not.toHaveBeenCalled();
  });

  it('stops an active pipeline on destroy', async () => {
    native.getStreamingPipelineStatus.mockResolvedValue({
      pipelineId: 'pipe-1',
      isRunning: true,
      chunksProcessed: 1,
      unitsRead: 1,
      unitsWritten: 0,
      error: null,
    });
    let settle!: (completion: unknown) => void;
    (
      createStreamingPipelineCompletionPromise as jest.Mock
    ).mockImplementationOnce(
      () => new Promise((resolve) => (settle = resolve))
    );
    native.stopStreamingPipeline.mockImplementationOnce(async () => {
      settle({ pipelineId: 'pipe-1', reason: 'stopped' });
    });
    const engine = await createEngine();
    await engine.spot('live_audio', 'live_text');
    await engine.destroy();

    expect(native.stopStreamingPipeline).toHaveBeenCalledWith('pipe-1');
    expect(native.destroyKws).toHaveBeenCalledWith(engine.instanceId);
  });
});
