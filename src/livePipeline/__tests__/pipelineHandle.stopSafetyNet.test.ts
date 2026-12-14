/**
 * The safety net of `stop()`: after a successful native stop the handle waits for the native
 * completion; when it never arrives, the native status decides (finished: end as 'stopped';
 * still running: keep waiting; status unreadable several times in a row: give up with
 * PIPELINE_STOP_FAILED). Real shared completion
 * promise, fake natives and a fake event emitter.
 */
const mockEmitter = {
  listeners: {} as Record<string, ((event: any) => void)[]>,
  addListener(event: string, callback: (event: any) => void) {
    (this.listeners[event] ??= []).push(callback);
    return {
      remove: () => {
        this.listeners[event] = (this.listeners[event] ?? []).filter(
          (cb) => cb !== callback
        );
      },
    };
  },
  emit(event: string, data: any) {
    (this.listeners[event] ?? []).forEach((cb) => cb(data));
  },
};

jest.mock('react-native', () => ({
  NativeModules: { SherpaOnnx: {} },
  NativeEventEmitter: jest.fn().mockImplementation(() => mockEmitter),
  Platform: { OS: 'ios' },
}));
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

import SherpaOnnx from '../../NativeSherpaOnnx';
import { resetFinishedStreamingPipelinesForTests } from '../../audiobuffer/streamingPipelineControl';
import {
  createLivePipelineHandle,
  STOP_COMPLETION_CHECK_MS,
  STOP_COMPLETION_MAX_CHECKS,
} from '../pipelineHandle';

const native = SherpaOnnx as unknown as Record<string, jest.Mock>;

const status = (isRunning: boolean, extra: Record<string, unknown> = {}) => ({
  pipelineId: 'p1',
  isRunning,
  chunksProcessed: 3,
  unitsRead: 30,
  unitsWritten: 7,
  error: null,
  ...extra,
});

/** Lets the promise chains of the handle run (fake timers do not tick microtasks on their own). */
const flush = async () => {
  for (let i = 0; i < 20; i += 1) await Promise.resolve();
};

let seq = 0;
let pid = 'p0';

describe('stop(): the completion safety net', () => {
  beforeEach(() => {
    jest.useFakeTimers();
    pid = `p${(seq += 1)}`; // every test its own pipeline: the shared completion map outlives a test
    resetFinishedStreamingPipelinesForTests();
    native.stopStreamingPipeline!.mockReset().mockResolvedValue(undefined);
    native.getStreamingPipelineStatus!.mockReset();
  });
  afterEach(() => jest.useRealTimers());

  it('ends as stopped when no completion arrives but the status says finished', async () => {
    // The first status call is the creation fallback (still running); the net asks later.
    native
      .getStreamingPipelineStatus!.mockResolvedValueOnce(status(true))
      .mockResolvedValue(status(false));
    const onCleanup = jest.fn();
    const handle = createLivePipelineHandle({
      instanceId: 'i',
      pipelineId: pid,
      onCleanup,
    });
    let stopped = false;
    const stopping = handle.stop().then(() => {
      stopped = true;
    });
    await flush();
    expect(stopped).toBe(false); // waits for the completion
    expect(onCleanup).not.toHaveBeenCalled();

    jest.advanceTimersByTime(STOP_COMPLETION_CHECK_MS);
    await stopping;
    expect(onCleanup).toHaveBeenCalledTimes(1);
    expect(onCleanup).toHaveBeenCalledWith(
      expect.objectContaining({ reason: 'stopped' })
    );
    // `completed` settles too, as stopped, with the counts of the status.
    await expect(handle.completed).resolves.toMatchObject({
      reason: 'stopped',
      unitsRead: 30,
      unitsWritten: 7,
    });
  });

  it('treats a pipeline the native side no longer knows as finished', async () => {
    native
      .getStreamingPipelineStatus!.mockResolvedValueOnce(status(true))
      .mockRejectedValue(
        Object.assign(new Error('gone'), { code: 'PIPELINE_NOT_FOUND' })
      );
    const handle = createLivePipelineHandle({
      instanceId: 'i',
      pipelineId: pid,
    });
    const stopping = handle.stop();
    await flush();
    jest.advanceTimersByTime(STOP_COMPLETION_CHECK_MS);
    await stopping;
    await expect(handle.completed).resolves.toMatchObject({
      reason: 'stopped',
    });
  });

  it('keeps the failure of a pipeline that had failed (status carries an error)', async () => {
    native
      .getStreamingPipelineStatus!.mockResolvedValueOnce(status(true))
      .mockResolvedValue(
        status(false, { error: 'boom', errorCode: 'STT_INTERNAL_ERROR' })
      );
    const handle = createLivePipelineHandle({
      instanceId: 'i',
      pipelineId: pid,
    });
    const stopping = handle.stop();
    await flush();
    jest.advanceTimersByTime(STOP_COMPLETION_CHECK_MS);
    await stopping; // stop() itself does not throw for a failed pipeline
    await expect(handle.completed).rejects.toMatchObject({
      code: 'STT_INTERNAL_ERROR',
    });
  });

  it('accepts a completion that arrives late, after one status check says it still runs', async () => {
    native.getStreamingPipelineStatus!.mockResolvedValue(status(true));
    const onCleanup = jest.fn();
    const handle = createLivePipelineHandle({
      instanceId: 'i',
      pipelineId: pid,
      onCleanup,
    });
    const stopping = handle.stop();
    await flush();
    jest.advanceTimersByTime(STOP_COMPLETION_CHECK_MS);
    await flush();
    const checks = native.getStreamingPipelineStatus!.mock.calls.length;
    expect(onCleanup).not.toHaveBeenCalled(); // still running: keeps waiting

    mockEmitter.emit('streamingPipelineCompleted', {
      pipelineId: pid,
      reason: 'stopped',
      chunksProcessed: 1,
      unitsRead: 1,
      unitsWritten: 1,
    });
    await stopping;
    expect(onCleanup).toHaveBeenCalledTimes(1);
    expect(onCleanup).toHaveBeenCalledWith(
      expect.objectContaining({ reason: 'stopped' })
    );
    // No further status check after the completion, and no timer is left behind.
    jest.advanceTimersByTime(STOP_COMPLETION_CHECK_MS * 5);
    await flush();
    expect(native.getStreamingPipelineStatus!.mock.calls.length).toBe(checks);
    expect(jest.getTimerCount()).toBe(0);
  });

  it('keeps waiting while the status says the pipeline still runs (a long last native step)', async () => {
    native.getStreamingPipelineStatus!.mockResolvedValue(status(true));
    const onCleanup = jest.fn();
    const handle = createLivePipelineHandle({
      instanceId: 'i',
      pipelineId: pid,
      onCleanup,
    });
    let settled = false;
    const stopping = handle.stop().finally(() => {
      settled = true;
    });
    for (let i = 0; i < STOP_COMPLETION_MAX_CHECKS * 3; i += 1) {
      await flush();
      jest.advanceTimersByTime(STOP_COMPLETION_CHECK_MS);
    }
    await flush();
    expect(settled).toBe(false);
    expect(onCleanup).not.toHaveBeenCalled();
    // One status check per interval, no busy loop (plus the one of the creation fallback).
    expect(native.getStreamingPipelineStatus!.mock.calls.length).toBe(
      STOP_COMPLETION_MAX_CHECKS * 3 + 1
    );
    mockEmitter.emit('streamingPipelineCompleted', {
      pipelineId: pid,
      reason: 'stopped',
    });
    await stopping;
    expect(onCleanup).toHaveBeenCalledWith(
      expect.objectContaining({ reason: 'stopped' })
    );
  });

  it('gives up with PIPELINE_STOP_FAILED when the status cannot be read several times in a row', async () => {
    native
      .getStreamingPipelineStatus!.mockResolvedValueOnce(status(true))
      .mockRejectedValue(
        Object.assign(new Error('bridge gone'), {
          code: 'PIPELINE_STATUS_FAILED',
        })
      );
    const onCleanup = jest.fn();
    const handle = createLivePipelineHandle({
      instanceId: 'i',
      pipelineId: pid,
      onCleanup,
    });
    const stopping = handle.stop();
    const outcome = stopping.then(
      () => null,
      (e: unknown) => e
    );
    for (let i = 0; i < STOP_COMPLETION_MAX_CHECKS; i += 1) {
      await flush();
      jest.advanceTimersByTime(STOP_COMPLETION_CHECK_MS);
    }
    await flush();
    await expect(outcome).resolves.toMatchObject({
      code: 'PIPELINE_STOP_FAILED',
    });
    expect(onCleanup).toHaveBeenCalledWith(
      expect.objectContaining({ reason: 'reject' })
    );
    expect(native.getStreamingPipelineStatus!.mock.calls.length).toBe(
      STOP_COMPLETION_MAX_CHECKS + 1
    );
  });

  it('does not touch the timers when the completion arrives at once', async () => {
    native.getStreamingPipelineStatus!.mockResolvedValue(status(true));
    const handle = createLivePipelineHandle({
      instanceId: 'i',
      pipelineId: pid,
    });
    const stopping = handle.stop();
    await flush();
    mockEmitter.emit('streamingPipelineCompleted', {
      pipelineId: pid,
      reason: 'stopped',
    });
    await stopping;
    expect(jest.getTimerCount()).toBe(0);
  });
});
