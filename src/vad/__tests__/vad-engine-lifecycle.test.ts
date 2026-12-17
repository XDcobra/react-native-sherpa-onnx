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
const mockDestroyVad = jest.fn();

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeVad: jest.fn().mockResolvedValue(undefined),
    destroyVad: (...args: unknown[]) => mockDestroyVad(...args),
    startVadPipeline: (...args: unknown[]) => mockStartVadPipeline(...args),
    getVadPipelineStatus: (...args: unknown[]) =>
      mockGetVadPipelineStatus(...args),
    stopVadPipeline: (...args: unknown[]) => mockStopVadPipeline(...args),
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

import type { VadPipelineHandle } from '../types';

const { createStreamingVad } = jest.requireActual(
  '../engine'
) as typeof import('../engine');

function emit(event: unknown, name = 'vadEvent') {
  mockListeners.filter((l) => l.name === name).forEach((l) => l.cb(event));
}

describe('VAD engine lifecycle', () => {
  beforeEach(() => {
    mockListeners = [];
    jest.clearAllMocks();
    mockStartVadPipeline.mockResolvedValue({ pipelineId: 'vad-p1' });
    mockStopVadPipeline.mockResolvedValue(undefined);
    mockDestroyVad.mockResolvedValue(undefined);
  });

  const startArgs = { audioIn: 'live_audio', segmentOut: 'seg_out' } as never;
  const makeVad = () =>
    createStreamingVad({
      modelSource: { kind: 'fs', path: '/models/silero-vad' },
      modelType: 'silero_vad',
    });

  it('rejects a second live start with VAD_PIPELINE_ALREADY_RUNNING while the first runs', async () => {
    const vad = await makeVad();
    await vad.process(startArgs);
    mockGetVadPipelineStatus.mockResolvedValue({
      pipelineId: 'vad-p1',
      isRunning: true,
    });
    await expect(vad.process(startArgs)).rejects.toMatchObject({
      code: 'VAD_PIPELINE_ALREADY_RUNNING',
    });
    expect(mockStartVadPipeline).toHaveBeenCalledTimes(1);
  });

  it('rejects the second of two concurrent live starts without a native call', async () => {
    const vad = await makeVad();
    const first = vad.process(startArgs);
    await expect(vad.process(startArgs)).rejects.toMatchObject({
      code: 'VAD_PIPELINE_ALREADY_RUNNING',
    });
    await first;
    expect(mockStartVadPipeline).toHaveBeenCalledTimes(1);
  });

  it('throws VAD_DESTROYED for every call after destroy', async () => {
    const vad = await makeVad();
    await vad.destroy();
    await expect(vad.process(startArgs)).rejects.toMatchObject({
      code: 'VAD_DESTROYED',
    });
  });

  it('stops the running pipeline before it frees the engine on destroy', async () => {
    const vad = await makeVad();
    const order: string[] = [];
    mockStopVadPipeline.mockImplementationOnce(async () => {
      order.push('stop');
      emit({
        type: 'pipeline.completed',
        instanceId: vad.instanceId,
        pipelineId: 'vad-p1',
        summary: { chunksProcessed: 1, segmentCount: 0, speechDurationUs: 0 },
      });
      emit(
        { pipelineId: 'vad-p1', reason: 'stopped' },
        'streamingPipelineCompleted'
      );
    });
    mockDestroyVad.mockImplementationOnce(async () => {
      order.push('destroy');
    });
    const handle = (await vad.process(startArgs)) as VadPipelineHandle;
    await vad.destroy();
    expect(order).toEqual(['stop', 'destroy']);
    expect(mockStopVadPipeline).toHaveBeenCalledWith('vad-p1');
    await expect(handle.completed).resolves.toBeDefined();
  });
});
