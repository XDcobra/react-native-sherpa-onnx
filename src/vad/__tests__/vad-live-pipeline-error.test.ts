type Listener = (event: unknown) => void;

let mockListeners: Array<{ name: string; cb: Listener }> = [];

jest.mock('react-native', () => ({
  NativeModules: { SherpaOnnx: {} },
  NativeEventEmitter: jest.fn(() => ({
    addListener: (name: string, cb: Listener) => {
      const entry = { name, cb };
      mockListeners.push(entry);
      return {
        remove: jest.fn(() => {
          mockListeners = mockListeners.filter((l) => l !== entry);
        }),
      };
    },
  })),
}));

const mockStartVadPipeline = jest.fn();
const mockGetVadPipelineStatus = jest.fn();
const mockStopVadPipeline = jest.fn();

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeVad: jest.fn().mockResolvedValue(undefined),
    destroyVad: jest.fn().mockResolvedValue(undefined),
    startVadPipeline: (...args: unknown[]) => mockStartVadPipeline(...args),
    getVadPipelineStatus: (...args: unknown[]) =>
      mockGetVadPipelineStatus(...args),
    stopVadPipeline: (...args: unknown[]) => mockStopVadPipeline(...args),
    getStreamingPipelineStatus: jest.fn().mockResolvedValue({
      pipelineId: 'vad-p1',
      isRunning: true,
    }),
  },
}));

jest.mock('../vadNativeBridge', () => ({
  buildVadInitBridgeOptions: jest.fn().mockResolvedValue({}),
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: (source: unknown) => String(source),
}));

jest.mock('../../audiobuffer/offlineRunId', () => ({
  resolveOfflineRunAudioBufferId: (source: unknown) => String(source),
}));

jest.mock('../../segmentbuffer/ids', () => ({
  ...jest.requireActual('../../segmentbuffer/ids'),
  resolvePipelineSegmentBufferId: (source: unknown) => String(source),
}));

import type { VadPipelineHandle, VadPipelineStatus } from '../types';

const { createStreamingVad } = jest.requireActual(
  '../engine'
) as typeof import('../engine');

function emit(event: unknown, name = 'vadEvent') {
  mockListeners.filter((l) => l.name === name).forEach((l) => l.cb(event));
}

async function startLive(): Promise<{
  instanceId: string;
  handle: VadPipelineHandle;
}> {
  const vad = await createStreamingVad({
    modelSource: { kind: 'fs', path: '/models/silero-vad' },
    modelType: 'silero_vad',
  });
  const handle = (await vad.process({
    audioIn: 'live_audio',
    segmentOut: 'seg_out',
  } as never)) as VadPipelineHandle;
  return { instanceId: vad.instanceId, handle };
}

describe('VAD live pipeline errors', () => {
  beforeEach(() => {
    mockListeners = [];
    jest.clearAllMocks();
    mockStartVadPipeline.mockResolvedValue({ pipelineId: 'vad-p1' });
    mockStopVadPipeline.mockResolvedValue(undefined);
  });

  it('settles completed after stop() with the worker summary that follows the native completion', async () => {
    const { instanceId, handle } = await startLive();
    // The stop waits for the completion, which waits for the worker's summary.
    const stopping = handle.stop();
    // Speech-state and error vadEvents are dropped after stop(); the summary is still taken.
    emit({
      type: 'pipeline.error',
      instanceId,
      pipelineId: 'vad-p1',
      error: 'stopped mid-chunk',
      errorCode: 'VAD_INTERNAL_ERROR',
    });
    emit(
      {
        pipelineId: 'vad-p1',
        reason: 'stopped',
        chunksProcessed: 4,
        unitsRead: 6400,
        unitsWritten: 1,
        error: null,
        errorCode: null,
      },
      'streamingPipelineCompleted'
    );
    await Promise.resolve();
    await Promise.resolve();
    emit({
      type: 'pipeline.completed',
      instanceId,
      pipelineId: 'vad-p1',
      summary: {
        chunksProcessed: 4,
        unitsRead: 6400,
        unitsWritten: 1,
        segmentCount: 1,
        speechDurationUs: 320000,
      },
    });
    await expect(handle.completed).resolves.toEqual({
      chunksProcessed: 4,
      unitsRead: 6400,
      unitsWritten: 1,
      segmentCount: 1,
      speechDurationUs: 320000,
    });
    await stopping;
    expect(mockListeners.some((l) => l.name === 'vadEvent')).toBe(false);
  });

  it('settles with the completion counts when no worker summary follows', async () => {
    jest.useFakeTimers();
    try {
      const { handle } = await startLive();
      const stopping = handle.stop();
      emit(
        {
          pipelineId: 'vad-p1',
          reason: 'stopped',
          chunksProcessed: 4,
          unitsRead: 6400,
          unitsWritten: 1,
          error: null,
          errorCode: null,
        },
        'streamingPipelineCompleted'
      );
      await Promise.resolve();
      await Promise.resolve();
      jest.advanceTimersByTime(500);
      await expect(handle.completed).resolves.toEqual({
        chunksProcessed: 4,
        unitsRead: 6400,
        unitsWritten: 1,
        segmentCount: 0,
        speechDurationUs: 0,
      });
      await stopping;
    } finally {
      jest.useRealTimers();
    }
  });

  it('rejects completed with the code of a native completion that failed', async () => {
    const { handle } = await startLive();
    emit(
      {
        pipelineId: 'vad-p1',
        reason: 'error',
        error:
          'Input live audio buffer live_audio was released or moved while the pipeline ran',
        errorCode: 'AUDIO_BUFFER_INVALIDATED',
      },
      'streamingPipelineCompleted'
    );
    await expect(handle.completed).rejects.toMatchObject({
      code: 'AUDIO_BUFFER_INVALIDATED',
    });
  });

  it('keeps the summary of the vadEvent completion when it comes first', async () => {
    const { instanceId, handle } = await startLive();
    emit({
      type: 'pipeline.completed',
      instanceId,
      pipelineId: 'vad-p1',
      summary: {
        chunksProcessed: 2,
        segmentCount: 3,
        speechDurationUs: 900000,
      },
    });
    emit(
      { pipelineId: 'vad-p1', reason: 'completed' },
      'streamingPipelineCompleted'
    );
    await expect(handle.completed).resolves.toMatchObject({
      chunksProcessed: 2,
      segmentCount: 3,
      speechDurationUs: 900000,
    });
  });

  it('rejects completed with the module code carried by pipeline.error', async () => {
    const { instanceId, handle } = await startLive();
    emit({
      type: 'pipeline.error',
      instanceId,
      pipelineId: 'vad-p1',
      error: 'Not enough memory',
      errorCode: 'VAD_OUT_OF_MEMORY',
    });
    await expect(handle.completed).rejects.toMatchObject({
      code: 'VAD_OUT_OF_MEMORY',
      message: 'VAD_OUT_OF_MEMORY: Not enough memory',
    });
  });

  it('keeps VAD_INTERNAL_ERROR for a pipeline.error without a code', async () => {
    const { instanceId, handle } = await startLive();
    emit({
      type: 'pipeline.error',
      instanceId,
      pipelineId: 'vad-p1',
      error: 'boom',
    });
    await expect(handle.completed).rejects.toMatchObject({
      code: 'VAD_INTERNAL_ERROR',
    });
  });

  it('exposes errorCode on getStatus', async () => {
    const { handle } = await startLive();
    mockGetVadPipelineStatus.mockResolvedValue({
      pipelineId: 'vad-p1',
      isRunning: false,
      isFlushing: false,
      queueDepth: 0,
      chunksProcessed: 1,
      unitsRead: 2,
      unitsWritten: 3,
      error: 'Not enough memory',
      errorCode: 'VAD_OUT_OF_MEMORY',
    });
    await expect(handle.getStatus()).resolves.toMatchObject({
      error: 'Not enough memory',
      errorCode: 'VAD_OUT_OF_MEMORY',
    });
    mockGetVadPipelineStatus.mockResolvedValue({
      pipelineId: 'vad-p1',
      isRunning: true,
      error: null,
    });
    await expect(handle.getStatus()).resolves.toMatchObject({
      errorCode: null,
    });
  });

  it('carries errorProvider and errorBuffer of a failed pipeline in the status', async () => {
    const { handle } = await startLive();
    mockGetVadPipelineStatus.mockResolvedValue({
      pipelineId: 'vad-p1',
      isRunning: false,
      isFlushing: false,
      queueDepth: 0,
      chunksProcessed: 1,
      unitsRead: 2,
      unitsWritten: 3,
      error: 'VAD_PROVIDER_FAILED: boom (execution provider nnapi)',
      errorCode: 'VAD_PROVIDER_FAILED',
      errorProvider: 'nnapi',
      errorBuffer: {
        bufferId: 'seg_out',
        bufferRole: 'output',
        bufferKind: 'liveSegment',
      },
    });
    await expect(handle.getStatus()).resolves.toMatchObject({
      errorProvider: 'nnapi',
      errorBuffer: {
        bufferId: 'seg_out',
        bufferRole: 'output',
        bufferKind: 'liveSegment',
      },
    });
  });

  it('rejects completed on a provider failure event like the native completion does', async () => {
    const { instanceId, handle } = await startLive();
    emit({
      type: 'pipeline.error',
      instanceId,
      pipelineId: 'vad-p1',
      error: 'VAD_PROVIDER_FAILED: boom (execution provider nnapi)',
      errorCode: 'VAD_PROVIDER_FAILED',
      errorProvider: 'nnapi',
    });
    await expect(handle.completed).rejects.toMatchObject({
      code: 'VAD_PROVIDER_FAILED',
      userInfo: { provider: 'nnapi', phase: 'run' },
    });
  });

  it('accepts a status without errorCode (optional like StreamingPipelineStatus)', () => {
    const status: VadPipelineStatus = {
      pipelineId: 'vad-p1',
      isRunning: true,
      isFlushing: false,
      queueDepth: 0,
      chunksProcessed: 0,
      unitsRead: 0,
      unitsWritten: 0,
      error: null,
    };
    expect(status.errorCode).toBeUndefined();
  });
});
