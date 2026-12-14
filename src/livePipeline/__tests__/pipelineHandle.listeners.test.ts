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
    await handle.stop();
    finish('stopped');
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

  it('runs onCleanup once, after the detach, with the flushFinal that was used', async () => {
    const order: string[] = [];
    detach.mockImplementationOnce(async () => {
      order.push('detach');
    });
    const onCleanup = jest.fn(async () => {
      order.push('cleanup');
    });
    const { handle, finish } = start({ attachedEngineId: 'eng', onCleanup });
    await handle.stop();
    finish('stopped');
    await handle.completed;
    expect(onCleanup).toHaveBeenCalledTimes(1);
    expect(onCleanup).toHaveBeenCalledWith({
      flushFinal: true,
      reason: 'stopped',
    });
    expect(order).toEqual(['detach', 'cleanup']);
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
    const flushNative = jest.fn(() => Promise.resolve());
    const resetNative = jest.fn(() => Promise.resolve());
    const stopNative = jest.fn(() => Promise.resolve());
    const getStatusNative = jest.fn(() => Promise.resolve({ ok: true }));
    const beforeStop = jest.fn();
    const { handle } = start({
      flushNative,
      resetNative,
      stopNative,
      getStatusNative,
      beforeStop,
    });
    await handle.flush();
    await handle.reset();
    await handle.stop();
    expect(await handle.getStatus()).toEqual({ ok: true });
    expect(flushNative).toHaveBeenCalledWith('p1');
    expect(resetNative).toHaveBeenCalledWith('p1');
    expect(stopNative).toHaveBeenCalledWith('p1');
    expect(beforeStop).toHaveBeenCalledTimes(1);
  });
});
