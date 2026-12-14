jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    stopStreamingPipeline: jest.fn(),
    flushStreamingPipeline: jest.fn(),
    resetStreamingPipeline: jest.fn(),
    getStreamingPipelineStatus: jest.fn(),
  },
}));
jest.mock('../../segment', () => ({
  detachSegmentationEngine: jest.fn(() => Promise.resolve()),
}));
jest.mock('../../audiobuffer/streamingPipelineCompletion', () => ({
  createStreamingPipelineCompletionPromise: jest.fn(),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { detachSegmentationEngine } from '../../segment';
import { createStreamingPipelineCompletionPromise } from '../../audiobuffer/streamingPipelineCompletion';
import { resetFinishedStreamingPipelinesForTests } from '../../audiobuffer/streamingPipelineControl';
import {
  assertNoActivePipeline,
  createLivePipelineHandle,
  type CreateLivePipelineHandleOptions,
} from '../pipelineHandle';

const native = SherpaOnnx as unknown as Record<string, jest.Mock>;
const detach = detachSegmentationEngine as jest.Mock;
const completionOf = createStreamingPipelineCompletionPromise as jest.Mock;

type Settle = {
  resolve: (reason: string) => void;
  reject: (error: Error) => void;
};

function startHandle(options?: CreateLivePipelineHandleOptions) {
  const settle = {} as Settle;
  completionOf.mockImplementationOnce(
    () =>
      new Promise((resolve, reject) => {
        settle.resolve = (reason) => resolve({ pipelineId: 'p1', reason });
        settle.reject = reject;
      })
  );
  const handle = createLivePipelineHandle({
    instanceId: 'inst',
    pipelineId: 'p1',
    attachedEngineId: 'eng1',
    ...options,
  });
  return { handle, settle };
}

describe('createLivePipelineHandle: the attached engine is detached once', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    resetFinishedStreamingPipelinesForTests();
    native.stopStreamingPipeline!.mockResolvedValue(undefined);
  });

  it.each([
    ['completed', true],
    ['outputFinalized', true],
    ['stopped', true],
  ])('after a natural completion (%s)', async (reason, flushFinal) => {
    const { handle, settle } = startHandle();
    settle.resolve(reason);
    await handle.completed;
    expect(detach).toHaveBeenCalledTimes(1);
    expect(detach).toHaveBeenCalledWith('eng1', { flushFinal });
    // A stop after the end changes nothing.
    await handle.stop();
    expect(detach).toHaveBeenCalledTimes(1);
  });

  it('after a completion that is an error, without a final flush', async () => {
    const { handle, settle } = startHandle();
    settle.resolve('error');
    await handle.completed;
    expect(detach).toHaveBeenCalledWith('eng1', { flushFinal: false });
  });

  it('after a rejected completed, without a final flush', async () => {
    const { handle, settle } = startHandle();
    settle.reject(new Error('boom'));
    await expect(handle.completed).rejects.toThrow('boom');
    expect(detach).toHaveBeenCalledTimes(1);
    expect(detach).toHaveBeenCalledWith('eng1', { flushFinal: false });
  });

  it('after a successful stop()', async () => {
    const { handle, settle } = startHandle();
    await handle.stop();
    expect(native.stopStreamingPipeline).toHaveBeenCalledWith('p1');
    expect(detach).toHaveBeenCalledTimes(1);
    expect(detach).toHaveBeenCalledWith('eng1', { flushFinal: true });
    // The native completion that follows does not detach again.
    settle.resolve('stopped');
    await handle.completed;
    await handle.stop();
    expect(detach).toHaveBeenCalledTimes(1);
  });

  it('after a failed stop(), which still rejects', async () => {
    native.stopStreamingPipeline!.mockRejectedValueOnce(new Error('no stop'));
    const { handle } = startHandle();
    await expect(handle.stop()).rejects.toThrow('no stop');
    expect(detach).toHaveBeenCalledTimes(1);
    expect(detach).toHaveBeenCalledWith('eng1', { flushFinal: false });
  });

  it('does not let a failing detach mask the stop', async () => {
    detach.mockRejectedValueOnce(new Error('detach failed'));
    const { handle } = startHandle();
    await expect(handle.stop()).resolves.toBeUndefined();
  });

  it('does nothing without an attached engine', async () => {
    const { handle, settle } = startHandle({
      instanceId: 'inst',
      pipelineId: 'p1',
      attachedEngineId: undefined,
    });
    await handle.stop();
    settle.resolve('completed');
    await handle.completed;
    expect(detach).not.toHaveBeenCalled();
  });

  it('takes the flushFinal policy of the caller', async () => {
    const { handle, settle } = startHandle({
      instanceId: 'inst',
      pipelineId: 'p1',
      attachedEngineId: 'eng1',
      flushFinalFor: () => true,
    });
    settle.resolve('error');
    await handle.completed;
    expect(detach).toHaveBeenCalledWith('eng1', { flushFinal: true });
  });

  it('does not raise an unhandled rejection for a failed pipeline nobody awaits', async () => {
    const { settle } = startHandle();
    const unhandled = jest.fn();
    process.on('unhandledRejection', unhandled);
    settle.reject(new Error('nobody awaits'));
    await new Promise((resolve) => setTimeout(resolve, 5));
    process.off('unhandledRejection', unhandled);
    expect(unhandled).not.toHaveBeenCalled();
  });
});

describe('assertNoActivePipeline', () => {
  beforeEach(() => jest.clearAllMocks());

  it('asks for the status only when the engine has a pipeline', async () => {
    await assertNoActivePipeline({
      code: 'STT_PIPELINE_ALREADY_RUNNING',
      instanceId: 'inst',
      activePipelineId: null,
      label: 'STT',
    });
    expect(native.getStreamingPipelineStatus).not.toHaveBeenCalled();
  });

  it('rejects with the coded error while the pipeline runs', async () => {
    native.getStreamingPipelineStatus!.mockResolvedValueOnce({
      isRunning: true,
    });
    await expect(
      assertNoActivePipeline({
        code: 'STT_PIPELINE_ALREADY_RUNNING',
        instanceId: 'inst',
        activePipelineId: 'p1',
        label: 'STT',
      })
    ).rejects.toMatchObject({
      code: 'STT_PIPELINE_ALREADY_RUNNING',
      message:
        'STT_PIPELINE_ALREADY_RUNNING: STT pipeline already running for engine inst',
    });
  });

  it('resolves when the pipeline ended', async () => {
    native.getStreamingPipelineStatus!.mockResolvedValueOnce({
      isRunning: false,
    });
    await expect(
      assertNoActivePipeline({
        code: 'STT_PIPELINE_ALREADY_RUNNING',
        instanceId: 'inst',
        activePipelineId: 'p1',
        label: 'STT',
      })
    ).resolves.toBeUndefined();
  });
});
