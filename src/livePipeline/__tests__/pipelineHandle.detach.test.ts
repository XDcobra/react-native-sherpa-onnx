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
    ['stopped', false],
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

  it('after a successful stop(), which waits for the completion and cancels without a final flush', async () => {
    const { handle, settle } = startHandle();
    let stopped = false;
    const stopping = handle.stop().then(() => {
      stopped = true;
    });
    await new Promise((resolve) => setTimeout(resolve, 5));
    expect(native.stopStreamingPipeline).toHaveBeenCalledWith('p1');
    // The native stop resolved, the completion has not arrived: nothing is cleaned up yet.
    expect(stopped).toBe(false);
    expect(detach).not.toHaveBeenCalled();
    settle.resolve('stopped');
    await stopping;
    expect(detach).toHaveBeenCalledTimes(1);
    expect(detach).toHaveBeenCalledWith('eng1', { flushFinal: false });
    await handle.completed;
    await handle.stop();
    expect(detach).toHaveBeenCalledTimes(1);
  });

  it('after a successful stop() whose completion is an error', async () => {
    const { handle, settle } = startHandle();
    const stopping = handle.stop();
    await new Promise((resolve) => setTimeout(resolve, 5));
    settle.reject(new Error('late failure'));
    await expect(stopping).resolves.toBeUndefined();
    expect(detach).toHaveBeenCalledTimes(1);
    expect(detach).toHaveBeenCalledWith('eng1', { flushFinal: false });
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
    const { handle, settle } = startHandle();
    const stopping = handle.stop();
    await new Promise((resolve) => setTimeout(resolve, 5));
    settle.resolve('stopped');
    await expect(stopping).resolves.toBeUndefined();
  });

  it('does nothing without an attached engine', async () => {
    const { handle, settle } = startHandle({
      instanceId: 'inst',
      pipelineId: 'p1',
      attachedEngineId: undefined,
    });
    const stopping = handle.stop();
    await new Promise((resolve) => setTimeout(resolve, 5));
    settle.resolve('stopped');
    await stopping;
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
