jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    // The native init answers hasModel from what it was given (a model folder or paths).
    initializeAlignment: jest.fn(
      async (
        instanceId: string,
        options: { modelDir?: string; modelPaths?: object }
      ) => ({
        instanceId,
        hasModel: Boolean(options?.modelDir || options?.modelPaths),
      })
    ),
    destroyAlignment: jest.fn().mockResolvedValue(undefined),
  },
}));

// The run of an engine call, standing in for a driver that makes several native calls (one per
// anchor): each test decides when its steps finish.
jest.mock('../alignTextToAudio', () => ({
  runAlignTextToAudio: jest.fn(),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createAlignment } from '../engine';
import { runAlignTextToAudio } from '../alignTextToAudio';

const native = SherpaOnnx as unknown as {
  destroyAlignment: jest.Mock;
};
const run = runAlignTextToAudio as jest.Mock;

const proportional = { mode: 'proportional' } as const;
const write = { outputSegmentBufferId: 'seg_out', segmentsWritten: 1 };

function gate() {
  let open!: () => void;
  const promise = new Promise<void>((resolve) => {
    open = resolve;
  });
  return { promise, open };
}

const flush = () => new Promise<void>((resolve) => setImmediate(resolve));

describe('AlignmentEngine.destroy', () => {
  beforeEach(() => {
    jest.clearAllMocks();
  });

  it('waits for a run with several native calls before it frees the model', async () => {
    const first = gate();
    const second = gate();
    const steps: string[] = [];
    run.mockImplementationOnce(async () => {
      await first.promise;
      steps.push('anchor 1');
      await second.promise;
      steps.push('anchor 2');
      return write;
    });
    native.destroyAlignment.mockImplementation(async () => {
      steps.push('native destroy');
    });
    const engine = await createAlignment();

    const call = engine.alignTextToAudio('t', 'a', 's', proportional);
    const destroying = engine.destroy();
    first.open();
    await flush();
    expect(native.destroyAlignment).not.toHaveBeenCalled();
    second.open();

    await expect(call).resolves.toEqual(write);
    await destroying;
    expect(steps).toEqual(['anchor 1', 'anchor 2', 'native destroy']);
    expect(native.destroyAlignment).toHaveBeenCalledTimes(1);
  });

  it('rejects calls made after destroy() started with ALIGNMENT_INSTANCE_NOT_FOUND', async () => {
    const open = gate();
    run.mockImplementationOnce(async () => {
      await open.promise;
      return write;
    });
    const engine = await createAlignment();
    const call = engine.alignTextToAudio('t', 'a', 's', proportional);
    const destroying = engine.destroy();

    await expect(
      engine.alignTextToAudio('t', 'a', 's', proportional)
    ).rejects.toMatchObject({ code: 'ALIGNMENT_INSTANCE_NOT_FOUND' });
    expect(run).toHaveBeenCalledTimes(1);

    open.open();
    await call;
    await destroying;
  });

  it('frees the model even when the run it waited for failed', async () => {
    run.mockRejectedValueOnce(new Error('ALIGNMENT_NATIVE_UNKNOWN: boom'));
    const engine = await createAlignment();
    const call = engine.alignTextToAudio('t', 'a', 's', proportional);
    const destroying = engine.destroy();

    await expect(call).rejects.toThrow('ALIGNMENT_NATIVE_UNKNOWN');
    await expect(destroying).resolves.toBeUndefined();
    expect(native.destroyAlignment).toHaveBeenCalledTimes(1);
  });

  it('returns the same promise when called again while it runs', async () => {
    const open = gate();
    run.mockImplementationOnce(async () => {
      await open.promise;
      return write;
    });
    const engine = await createAlignment();
    const call = engine.alignTextToAudio('t', 'a', 's', proportional);
    const first = engine.destroy();
    const second = engine.destroy();

    expect(second).toBe(first);
    open.open();
    await call;
    await first;
    expect(native.destroyAlignment).toHaveBeenCalledTimes(1);
  });

  it('does not wait for the runs of another engine', async () => {
    const open = gate();
    run.mockImplementationOnce(async () => {
      await open.promise;
      return write;
    });
    const busy = await createAlignment();
    const idle = await createAlignment();
    const call = busy.alignTextToAudio('t', 'a', 's', proportional);

    await idle.destroy();
    expect(native.destroyAlignment).toHaveBeenCalledWith(idle.instanceId);

    open.open();
    await call;
    await busy.destroy();
  });

  it('passes a failed native destroy on as the rejection of destroy()', async () => {
    native.destroyAlignment.mockRejectedValueOnce(
      Object.assign(new Error('ALIGNMENT_DESTROY_FAILED: boom'), {
        code: 'ALIGNMENT_DESTROY_FAILED',
      })
    );
    const engine = await createAlignment();

    await expect(engine.destroy()).rejects.toMatchObject({
      code: 'ALIGNMENT_DESTROY_FAILED',
    });
  });

  it('retries the native destroy after a failed one', async () => {
    native.destroyAlignment.mockRejectedValueOnce(
      Object.assign(new Error('ALIGNMENT_DESTROY_FAILED: boom'), {
        code: 'ALIGNMENT_DESTROY_FAILED',
      })
    );
    const engine = await createAlignment();

    await expect(engine.destroy()).rejects.toMatchObject({
      code: 'ALIGNMENT_DESTROY_FAILED',
    });
    await expect(engine.destroy()).resolves.toBeUndefined();
    expect(native.destroyAlignment).toHaveBeenCalledTimes(2);
    // A destroy that went through is not repeated.
    await engine.destroy();
    expect(native.destroyAlignment).toHaveBeenCalledTimes(2);
    await expect(
      engine.alignTextToAudio('t', 'a', 's', proportional)
    ).rejects.toMatchObject({ code: 'ALIGNMENT_INSTANCE_NOT_FOUND' });
  });
});
