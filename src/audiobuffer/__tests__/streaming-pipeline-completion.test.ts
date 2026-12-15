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

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    getStreamingPipelineStatus: jest.fn(() => new Promise(() => {})),
  },
}));

import { createStreamingPipelineCompletionPromise } from '../streamingPipelineCompletion';
import {
  markPipelineCompletionHandled,
  resetFinishedStreamingPipelinesForTests,
  runStreamingPipelineControl,
  runStreamingPipelineFlush,
  runStreamingPipelineStop,
} from '../streamingPipelineControl';

function emit(event: unknown) {
  mockListeners.forEach((cb) => cb(event));
}

const base = {
  chunksProcessed: 2,
  unitsRead: 10,
  unitsWritten: 4,
};

describe('streaming pipeline completion', () => {
  beforeEach(() => {
    mockListeners = [];
  });

  it('names the provider of a provider failure from the event field', async () => {
    const promise = createStreamingPipelineCompletionPromise('p-prov-event');
    emit({
      pipelineId: 'p-prov-event',
      reason: 'error',
      ...base,
      error: 'STT_PROVIDER_FAILED: boom (execution provider nnapi)',
      errorCode: 'STT_PROVIDER_FAILED',
      errorProvider: 'coreml',
    });
    await expect(promise).rejects.toMatchObject({
      code: 'STT_PROVIDER_FAILED',
      userInfo: { provider: 'coreml', phase: 'run' },
      completion: { errorProvider: 'coreml' },
    });
  });

  it('names the provider of a provider failure from the status field', async () => {
    const native = jest.requireMock('../../NativeSherpaOnnx').default;
    native.getStreamingPipelineStatus.mockResolvedValueOnce({
      pipelineId: 'p-prov-status',
      isRunning: false,
      ...base,
      error: 'VAD_PROVIDER_FAILED: boom (execution provider nnapi)',
      errorCode: 'VAD_PROVIDER_FAILED',
      errorProvider: 'xnnpack',
    });
    const promise = createStreamingPipelineCompletionPromise('p-prov-status');
    await expect(promise).rejects.toMatchObject({
      code: 'VAD_PROVIDER_FAILED',
      userInfo: { provider: 'xnnpack', phase: 'run' },
    });
  });

  it('rejects with the module error code of the failure', async () => {
    const promise = createStreamingPipelineCompletionPromise('p-oom');
    emit({
      pipelineId: 'p-oom',
      reason: 'error',
      ...base,
      error: 'Not enough memory for speech-to-text',
      errorCode: 'STT_OUT_OF_MEMORY',
    });
    await expect(promise).rejects.toMatchObject({
      code: 'STT_OUT_OF_MEMORY',
      message: 'STT_OUT_OF_MEMORY: Not enough memory for speech-to-text',
      completion: { errorCode: 'STT_OUT_OF_MEMORY' },
    });
  });

  it('keeps PIPELINE_FAILED for a failure without a code', async () => {
    const promise = createStreamingPipelineCompletionPromise('p-plain');
    emit({
      pipelineId: 'p-plain',
      reason: 'error',
      ...base,
      error: 'boom',
      errorCode: null,
    });
    await expect(promise).rejects.toMatchObject({ code: 'PIPELINE_FAILED' });
  });

  it('rejects with a non-out-of-memory module code too', async () => {
    const promise = createStreamingPipelineCompletionPromise('p-kws');
    emit({
      pipelineId: 'p-kws',
      reason: 'error',
      ...base,
      error: 'decode failed',
      errorCode: 'KWS_INTERNAL_ERROR',
    });
    await expect(promise).rejects.toMatchObject({
      code: 'KWS_INTERNAL_ERROR',
    });
  });

  it('falls back to PIPELINE_FAILED for an absent or empty code', async () => {
    const absent = createStreamingPipelineCompletionPromise('p-absent');
    emit({ pipelineId: 'p-absent', reason: 'error', ...base, error: 'x' });
    await expect(absent).rejects.toMatchObject({ code: 'PIPELINE_FAILED' });

    const empty = createStreamingPipelineCompletionPromise('p-empty');
    emit({
      pipelineId: 'p-empty',
      reason: 'error',
      ...base,
      error: 'x',
      errorCode: '',
    });
    await expect(empty).rejects.toMatchObject({ code: 'PIPELINE_FAILED' });
  });

  it('resolves a completed pipeline with no error code', async () => {
    const promise = createStreamingPipelineCompletionPromise('p-ok');
    emit({ pipelineId: 'p-ok', reason: 'completed', ...base, error: null });
    await expect(promise).resolves.toMatchObject({
      reason: 'completed',
      error: null,
      errorCode: null,
    });
  });

  describe('control calls on a finished pipeline', () => {
    beforeEach(() => {
      resetFinishedStreamingPipelinesForTests();
    });

    it('rejects flush and reset with the failure of a pipeline that already failed', async () => {
      const completed = createStreamingPipelineCompletionPromise('p-punct');
      emit({
        pipelineId: 'p-punct',
        reason: 'error',
        ...base,
        error: 'Not enough memory for punctuation',
        errorCode: 'PUNCTUATION_OUT_OF_MEMORY',
      });
      await expect(completed).rejects.toMatchObject({
        code: 'PUNCTUATION_OUT_OF_MEMORY',
      });
      const native = jest
        .fn()
        .mockRejectedValue(new Error('Pipeline not found'));
      await expect(
        runStreamingPipelineControl('p-punct', native)
      ).rejects.toMatchObject({
        code: 'PUNCTUATION_OUT_OF_MEMORY',
        message: 'PUNCTUATION_OUT_OF_MEMORY: Not enough memory for punctuation',
        completion: { errorCode: 'PUNCTUATION_OUT_OF_MEMORY' },
      });
      expect(native).not.toHaveBeenCalled();
      await expect(
        runStreamingPipelineFlush('p-punct', native)
      ).rejects.toMatchObject({ code: 'PUNCTUATION_OUT_OF_MEMORY' });
      expect(native).not.toHaveBeenCalled();
    });

    it('a control call that raced the completion rejects like completed once JS saw the event', async () => {
      const completed = createStreamingPipelineCompletionPromise('p-race');
      // The call is in flight when the completion arrives; native then rejects it.
      const native = jest.fn(async () => {
        emit({
          pipelineId: 'p-race',
          reason: 'error',
          ...base,
          error: 'STT_PROVIDER_FAILED: boom (execution provider nnapi)',
          errorCode: 'STT_PROVIDER_FAILED',
          errorProvider: 'nnapi',
        });
        throw Object.assign(new Error('boom'), {
          code: 'STT_PROVIDER_FAILED',
          userInfo: { provider: 'nnapi', phase: 'run' },
        });
      });
      await expect(
        runStreamingPipelineControl('p-race', native)
      ).rejects.toMatchObject({
        code: 'STT_PROVIDER_FAILED',
        userInfo: { provider: 'nnapi', phase: 'run' },
        completion: { errorProvider: 'nnapi' },
      });
      await completed.catch(() => undefined);
    });

    it('a control call that raced the completion keeps native code and userInfo when JS has not seen the event', async () => {
      const native = jest.fn().mockRejectedValue(
        Object.assign(new Error('boom'), {
          code: 'STT_PROVIDER_FAILED',
          userInfo: { provider: 'nnapi', phase: 'run' },
        })
      );
      await expect(
        runStreamingPipelineControl('p-race-unseen', native)
      ).rejects.toMatchObject({
        code: 'STT_PROVIDER_FAILED',
        userInfo: { provider: 'nnapi', phase: 'run' },
      });
    });

    it('rejects reset with PIPELINE_NOT_RUNNING after a normal end, flush resolves', async () => {
      const completed = createStreamingPipelineCompletionPromise('p-done');
      emit({ pipelineId: 'p-done', reason: 'completed', ...base, error: null });
      await completed;
      const reset = jest.fn();
      await expect(
        runStreamingPipelineControl('p-done', reset)
      ).rejects.toMatchObject({ code: 'PIPELINE_NOT_RUNNING' });
      const flush = jest.fn();
      await expect(
        runStreamingPipelineFlush('p-done', flush)
      ).resolves.toBeUndefined();
      expect(reset).not.toHaveBeenCalled();
      expect(flush).not.toHaveBeenCalled();
    });

    it('sends flush while the pipeline runs', async () => {
      const flush = jest.fn().mockResolvedValue(undefined);
      await runStreamingPipelineFlush('p-flush-live', flush);
      expect(flush).toHaveBeenCalledTimes(1);
    });

    it('passes the call through while the pipeline runs', async () => {
      const native = jest.fn().mockResolvedValue('ok');
      await expect(runStreamingPipelineControl('p-live', native)).resolves.toBe(
        'ok'
      );
    });

    it('does not send stop once the pipeline finished, and sends it while it runs', async () => {
      const stop = jest.fn().mockResolvedValue(undefined);
      await runStreamingPipelineStop('p-running', stop);
      expect(stop).toHaveBeenCalledTimes(1);

      const completed = createStreamingPipelineCompletionPromise('p-stop-done');
      emit({
        pipelineId: 'p-stop-done',
        reason: 'completed',
        ...base,
        error: null,
      });
      await completed;
      const lateStop = jest.fn();
      await expect(
        runStreamingPipelineStop('p-stop-done', lateStop)
      ).resolves.toBeUndefined();
      expect(lateStop).not.toHaveBeenCalled();
    });
  });

  it('does not raise an unhandled rejection for a failed pipeline nobody awaits', async () => {
    const unhandled = jest.fn();
    process.on('unhandledRejection', unhandled);
    try {
      const derived = markPipelineCompletionHandled(
        createStreamingPipelineCompletionPromise('p-unawaited').finally(
          () => undefined
        )
      );
      emit({
        pipelineId: 'p-unawaited',
        reason: 'error',
        ...base,
        error: 'boom',
        errorCode: 'STT_OUT_OF_MEMORY',
      });
      await new Promise((resolve) => setTimeout(resolve, 20));
      expect(unhandled).not.toHaveBeenCalled();
      // A caller that does await it still gets the rejection.
      await expect(derived).rejects.toMatchObject({
        code: 'STT_OUT_OF_MEMORY',
      });
    } finally {
      process.off('unhandledRejection', unhandled);
    }
  });
});
