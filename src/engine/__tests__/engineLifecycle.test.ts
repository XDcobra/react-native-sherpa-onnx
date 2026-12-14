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
});

describe('createInstanceIdFactory', () => {
  it('counts per factory', () => {
    const a = createInstanceIdFactory('stt');
    const b = createInstanceIdFactory('stt');
    expect([a(), a(), b()]).toEqual(['stt_1', 'stt_2', 'stt_1']);
  });
});
