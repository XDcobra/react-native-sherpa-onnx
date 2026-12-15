jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: { getStreamingPipelineStatus: jest.fn() },
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import {
  createEngineLifecycle,
  createInstanceIdFactory,
} from '../engineLifecycle';

function pipeline(stop: () => Promise<void> = () => Promise.resolve()) {
  let settle!: () => void;
  const completed = new Promise<unknown>((resolve) => {
    settle = () => resolve(undefined);
  });
  return { pipelineId: 'p1', completed, stop: jest.fn(stop), settle };
}

const make = () =>
  createEngineLifecycle({
    destroyedCode: 'STT_DESTROYED',
    instanceId: 'stt_1',
    label: 'STT engine',
  });

describe('createEngineLifecycle', () => {
  it('lets calls through until the engine is destroyed, then throws the coded error', async () => {
    const lifecycle = make();
    expect(() => lifecycle.guard()).not.toThrow();
    await lifecycle.destroyOnce(() => Promise.resolve());
    expect(lifecycle.destroyed).toBe(true);
    expect(() => lifecycle.guard()).toThrow(
      expect.objectContaining({
        code: 'STT_DESTROYED',
        message:
          'STT_DESTROYED: STT engine stt_1 has been destroyed; cannot call methods on it.',
      })
    );
  });

  it('guards from the first destroy call, before the native free finished', () => {
    const lifecycle = make();
    lifecycle
      .destroyOnce(() => new Promise(() => undefined))
      .catch(() => undefined);
    expect(() => lifecycle.guard()).toThrow(
      expect.objectContaining({ code: 'STT_DESTROYED' })
    );
  });

  it('shares one native call between concurrent destroy calls', async () => {
    const lifecycle = make();
    let release!: () => void;
    const native = jest.fn(
      () => new Promise<void>((resolve) => (release = resolve))
    );
    const a = lifecycle.destroyOnce(native);
    const b = lifecycle.destroyOnce(native);
    expect(a).toBe(b);
    release();
    await a;
    await lifecycle.destroyOnce(native);
    expect(native).toHaveBeenCalledTimes(1);
  });

  it('runs the native free again after it failed', async () => {
    const lifecycle = make();
    const native = jest
      .fn<Promise<void>, []>()
      .mockRejectedValueOnce(new Error('free failed'))
      .mockResolvedValueOnce(undefined);
    await expect(lifecycle.destroyOnce(native)).rejects.toThrow('free failed');
    expect(lifecycle.destroyed).toBe(true);
    await expect(lifecycle.destroyOnce(native)).resolves.toBeUndefined();
    expect(native).toHaveBeenCalledTimes(2);
  });

  it('stops the active pipeline before the native free', async () => {
    const lifecycle = make();
    const order: string[] = [];
    const handle = pipeline(async () => {
      order.push('stop');
    });
    lifecycle.trackPipeline(handle);
    expect(lifecycle.activePipelineId).toBe('p1');
    await lifecycle.destroyOnce(async () => {
      order.push('destroy');
    });
    expect(order).toEqual(['stop', 'destroy']);
    expect(lifecycle.activePipeline).toBeNull();
  });

  it('still frees the engine when the stop of the pipeline fails', async () => {
    const lifecycle = make();
    lifecycle.trackPipeline(
      pipeline(() => Promise.reject(new Error('already gone')))
    );
    const native = jest.fn(() => Promise.resolve());
    await expect(lifecycle.destroyOnce(native)).resolves.toBeUndefined();
    expect(native).toHaveBeenCalledTimes(1);
  });

  it('does not stop a pipeline that settled or was replaced', async () => {
    const lifecycle = make();
    const first = pipeline();
    lifecycle.trackPipeline(first);
    first.settle();
    await first.completed;
    await Promise.resolve();
    expect(lifecycle.activePipeline).toBeNull();

    const older = pipeline();
    const newer = pipeline();
    lifecycle.trackPipeline(older);
    lifecycle.trackPipeline(newer);
    older.settle();
    await older.completed;
    await Promise.resolve();
    expect(lifecycle.activePipeline).toBe(newer);
    await lifecycle.destroyOnce(() => Promise.resolve());
    expect(older.stop).not.toHaveBeenCalled();
    expect(newer.stop).toHaveBeenCalledTimes(1);
  });

  it('stops, and does not track, a pipeline whose start finished after the destroy began', async () => {
    const lifecycle = make();
    let finishStart!: () => void;
    const late = pipeline();
    const starting = lifecycle.startPipeline(
      { code: 'STT_PIPELINE_ALREADY_RUNNING', label: 'STT' },
      () =>
        new Promise<ReturnType<typeof pipeline>>(
          (resolve) => (finishStart = () => resolve(late))
        )
    );
    await lifecycle.destroyOnce(() => Promise.resolve());
    finishStart();
    await starting;
    expect(late.stop).toHaveBeenCalledTimes(1);
    expect(lifecycle.activePipeline).toBeNull();
  });
});

describe('createEngineLifecycle.startPipeline', () => {
  const status = SherpaOnnx.getStreamingPipelineStatus as jest.Mock;
  const options = { code: 'STT_PIPELINE_ALREADY_RUNNING', label: 'STT' };
  beforeEach(() => status.mockReset());

  it('starts and tracks the first pipeline without a status call', async () => {
    const lifecycle = make();
    const handle = pipeline();
    await expect(
      lifecycle.startPipeline(options, async () => handle)
    ).resolves.toBe(handle);
    expect(status).not.toHaveBeenCalled();
    expect(lifecycle.activePipeline).toBe(handle);
  });

  it('rejects the second of two concurrent starts without a native call', async () => {
    const lifecycle = make();
    let finish!: () => void;
    const first = pipeline();
    const startNative = jest.fn(
      () =>
        new Promise<ReturnType<typeof pipeline>>(
          (r) => (finish = () => r(first))
        )
    );
    const a = lifecycle.startPipeline(options, startNative);
    const secondNative = jest.fn(async () => pipeline());
    await expect(
      lifecycle.startPipeline(options, secondNative)
    ).rejects.toMatchObject({
      code: 'STT_PIPELINE_ALREADY_RUNNING',
      message:
        'STT_PIPELINE_ALREADY_RUNNING: STT pipeline already running for engine stt_1',
    });
    expect(secondNative).not.toHaveBeenCalled();
    finish();
    await a;
    expect(startNative).toHaveBeenCalledTimes(1);
  });

  it('rejects while the last pipeline still runs and starts when it ended', async () => {
    const lifecycle = make();
    lifecycle.trackPipeline(pipeline());
    status.mockResolvedValueOnce({ isRunning: true });
    await expect(
      lifecycle.startPipeline(options, async () => pipeline())
    ).rejects.toMatchObject({ code: 'STT_PIPELINE_ALREADY_RUNNING' });
    status.mockResolvedValueOnce({ isRunning: false });
    const next = pipeline();
    await expect(
      lifecycle.startPipeline(options, async () => next)
    ).resolves.toBe(next);
    expect(lifecycle.activePipeline).toBe(next);
  });

  it('gives the slot back when the start fails', async () => {
    const lifecycle = make();
    await expect(
      lifecycle.startPipeline(options, () =>
        Promise.reject(new Error('no start'))
      )
    ).rejects.toThrow('no start');
    const next = pipeline();
    await expect(
      lifecycle.startPipeline(options, async () => next)
    ).resolves.toBe(next);
  });

  it('counts a status that rejects with a pipeline-not-found code as not running', async () => {
    const lifecycle = make();
    lifecycle.trackPipeline(pipeline());
    status.mockRejectedValueOnce(
      Object.assign(new Error('gone'), { code: 'PIPELINE_NOT_FOUND' })
    );
    const next = pipeline();
    await expect(
      lifecycle.startPipeline(options, async () => next)
    ).resolves.toBe(next);
    status.mockRejectedValueOnce(
      Object.assign(new Error('gone'), { code: 'VAD_PIPELINE_NOT_FOUND' })
    );
    const after = pipeline();
    await expect(
      lifecycle.startPipeline(options, async () => after)
    ).resolves.toBe(after);
  });

  it('passes on any other status failure and gives the slot back', async () => {
    const lifecycle = make();
    lifecycle.trackPipeline(pipeline());
    status.mockRejectedValueOnce(new Error('status failed'));
    await expect(
      lifecycle.startPipeline(options, async () => pipeline())
    ).rejects.toThrow('status failed');
    status.mockResolvedValueOnce({ isRunning: false });
    await expect(
      lifecycle.startPipeline(options, async () => pipeline())
    ).resolves.toBeDefined();
  });

  it('does not ask the status of a pipeline that stopped: the cleared id needs no call', async () => {
    const lifecycle = make();
    const handle = pipeline();
    lifecycle.trackPipeline(handle);
    handle.settle();
    await handle.completed;
    await Promise.resolve();
    await lifecycle.startPipeline(options, async () => pipeline());
    expect(status).not.toHaveBeenCalled();
  });
});

describe('createInstanceIdFactory', () => {
  it('counts per factory', () => {
    const a = createInstanceIdFactory('stt');
    const b = createInstanceIdFactory('stt');
    const pattern = /^stt_([a-z0-9]+)_(\d+)$/;
    const ids = [a(), a(), b()];
    expect(ids.map((id) => id.replace(pattern, '$2'))).toEqual(['1', '2', '1']);
    // One token per JS context: a context that starts again counts from 1 under another one.
    expect(new Set(ids.map((id) => id.replace(pattern, '$1'))).size).toBe(1);
  });
});
