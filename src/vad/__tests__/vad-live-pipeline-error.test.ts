type Listener = (event: unknown) => void;

let mockListeners: Listener[] = [];

jest.mock('react-native', () => ({
  NativeModules: { SherpaOnnx: {} },
  NativeEventEmitter: jest.fn(() => ({
    addListener: (_name: string, cb: Listener) => {
      mockListeners.push(cb);
      return { remove: jest.fn() };
    },
  })),
}));

const mockStartVadPipeline = jest.fn();
const mockGetVadPipelineStatus = jest.fn();

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeVad: jest.fn().mockResolvedValue(undefined),
    destroyVad: jest.fn().mockResolvedValue(undefined),
    startVadPipeline: (...args: unknown[]) => mockStartVadPipeline(...args),
    getVadPipelineStatus: (...args: unknown[]) =>
      mockGetVadPipelineStatus(...args),
  },
}));

jest.mock('../vadNativeBridge', () => ({
  buildVadInitBridgeOptions: jest.fn().mockResolvedValue({}),
}));

jest.mock('../../audiobuffer', () => ({
  resolvePipelineAudioBufferId: (source: unknown) => String(source),
}));

jest.mock('../../segmentbuffer', () => ({
  resolvePipelineSegmentBufferId: (source: unknown) => String(source),
}));

import type { VadPipelineHandle, VadPipelineStatus } from '../types';

const { createStreamingVad } = jest.requireActual(
  '../engine'
) as typeof import('../engine');

function emit(event: unknown) {
  mockListeners.forEach((cb) => cb(event));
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
      message: 'Not enough memory',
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
