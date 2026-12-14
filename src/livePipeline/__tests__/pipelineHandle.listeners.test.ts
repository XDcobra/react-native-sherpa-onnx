jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    stopStreamingPipeline: jest.fn(() => Promise.resolve()),
    flushStreamingPipeline: jest.fn(() => Promise.resolve()),
    resetStreamingPipeline: jest.fn(() => Promise.resolve()),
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
import { createLivePipelineHandle } from '../pipelineHandle';

const completionOf = createStreamingPipelineCompletionPromise as jest.Mock;
const detach = detachSegmentationEngine as jest.Mock;

function start(options: Record<string, unknown> = {}) {
  let resolve!: (value: unknown) => void;
  completionOf.mockImplementationOnce(() => new Promise((r) => (resolve = r)));
  const handle = createLivePipelineHandle({
    instanceId: 'inst',
    pipelineId: 'p1',
    ...options,
  });
  return { handle, finish: (reason: string) => resolve({ reason }) };
}

describe('createLivePipelineHandle: listeners and module cleanup', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    resetFinishedStreamingPipelinesForTests();
  });

  it('removes every listener once, however the pipeline ends', async () => {
    const a = jest.fn();
    const b = jest.fn();
    const { handle, finish } = start({ removeListeners: [a, b] });
    const stopping = handle.stop();
    await new Promise((resolve) => setTimeout(resolve, 5));
    finish('stopped');
    await stopping;
    await handle.completed;
    await handle.stop();
    expect(a).toHaveBeenCalledTimes(1);
    expect(b).toHaveBeenCalledTimes(1);
  });

  it('removes the listeners on a natural completion', async () => {
    const a = jest.fn();
    const { handle, finish } = start({ removeListeners: [a] });
    finish('completed');
    await handle.completed;
    expect(a).toHaveBeenCalledTimes(1);
  });

  it('keeps cleaning up when a listener throws', async () => {
    const bad = jest.fn(() => {
      throw new Error('gone');
    });
    const good = jest.fn();
    const { handle, finish } = start({ removeListeners: [bad, good] });
    finish('completed');
    await handle.completed;
    expect(good).toHaveBeenCalledTimes(1);
  });

  it('runs the cleanup in order after a stop: native stop, completion, listeners removed, detach, onCleanup', async () => {
    const order: string[] = [];
    (SherpaOnnx.stopStreamingPipeline as jest.Mock).mockImplementationOnce(
      async () => {
        order.push('native stop');
      }
    );
    detach.mockImplementationOnce(async () => {
      order.push('detach');
    });
    const onCleanup = jest.fn(async () => {
      order.push('onCleanup');
    });
    const removeListener = jest.fn(() => {
      order.push('listener removed');
    });
    const { handle, finish } = start({
      attachedEngineId: 'eng',
      onCleanup,
      removeListeners: [removeListener],
    });
    const stopping = handle.stop();
    await new Promise((resolve) => setTimeout(resolve, 5));
    order.push('completion');
    finish('stopped');
    await stopping;
    expect(order).toEqual([
      'native stop',
      'completion',
      'listener removed',
      'detach',
      'onCleanup',
    ]);
    expect(onCleanup).toHaveBeenCalledTimes(1);
    expect(onCleanup).toHaveBeenCalledWith({
      flushFinal: false,
      reason: 'stopped',
    });
  });

  it('keeps the listeners until the tail events arrived (an iOS-like native whose stop resolves first)', async () => {
    // Fake iOS native: stop() resolves at once, the tail segment events and the completion
    // follow later.
    const received: string[] = [];
    const listeners = new Set<(segment: string) => void>();
    const emitTail = (segment: string) =>
      listeners.forEach((listener) => listener(segment));
    const listener = (segment: string) => received.push(segment);
    listeners.add(listener);
    const removeListener = jest.fn(() => listeners.delete(listener));
    const { handle, finish } = start({
      attachedEngineId: 'eng',
      removeListeners: [removeListener],
    });
    const stopping = handle.stop();
    await new Promise((resolve) => setTimeout(resolve, 5));
    expect(removeListener).not.toHaveBeenCalled();
    emitTail('tail 1');
    emitTail('tail 2');
    finish('stopped');
    await stopping;
    emitTail('after the end');
    expect(received).toEqual(['tail 1', 'tail 2']);
    expect(removeListener).toHaveBeenCalledTimes(1);
    expect(detach).toHaveBeenCalledWith('eng', { flushFinal: false });
  });

  it('releases the listeners and the engine at once when the native stop fails', async () => {
    (SherpaOnnx.stopStreamingPipeline as jest.Mock).mockRejectedValueOnce(
      new Error('no stop')
    );
    const removeListener = jest.fn();
    const { handle } = start({
      attachedEngineId: 'eng',
      removeListeners: [removeListener],
    });
    await expect(handle.stop()).rejects.toThrow('no stop');
    expect(removeListener).toHaveBeenCalledTimes(1);
    expect(detach).toHaveBeenCalledWith('eng', { flushFinal: false });
  });

  it('keeps a completion that has no reason as completed', async () => {
    const onCleanup = jest.fn();
    let resolve!: (value: unknown) => void;
    const completed = new Promise((r) => (resolve = r));
    const handle = createLivePipelineHandle({
      instanceId: 'inst',
      pipelineId: 'p1',
      completed,
      onCleanup,
    });
    resolve({ segmentCount: 2 });
    await handle.completed;
    expect(onCleanup).toHaveBeenCalledWith({
      flushFinal: true,
      reason: 'completed',
    });
  });

  it('uses the native overrides of a module with its own controls', async () => {
    const flush = jest.fn(() => Promise.resolve());
    const reset = jest.fn(() => Promise.resolve());
    const stop = jest.fn(() => Promise.resolve());
    const getStatus = jest.fn(() => Promise.resolve({ ok: true }));
    const beforeStop = jest.fn();
    const { handle, finish } = start({
      natives: { flush, reset, stop, getStatus },
      beforeStop,
    });
    await handle.flush();
    await handle.reset();
    const stopping = handle.stop();
    await new Promise((resolve) => setTimeout(resolve, 5));
    finish('stopped');
    await stopping;
    expect(await handle.getStatus()).toEqual({ ok: true });
    expect(flush).toHaveBeenCalledWith('p1');
    expect(reset).toHaveBeenCalledWith('p1');
    expect(stop).toHaveBeenCalledWith('p1');
    expect(beforeStop).toHaveBeenCalledTimes(1);
  });
});
