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
      message: 'Not enough memory for speech-to-text',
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
});
