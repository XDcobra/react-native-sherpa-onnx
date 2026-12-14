jest.mock('react-native', () => ({
  NativeEventEmitter: jest.fn(),
  NativeModules: { SherpaOnnx: {} },
}));

import { pipelineFailureError } from '../streamingPipelineControl';

describe('pipelineFailureError', () => {
  const base = {
    pipelineId: 'p1',
    reason: 'error' as const,
    chunksProcessed: 0,
    unitsRead: 0,
    unitsWritten: 0,
  };

  type Failed = Error & {
    code: string;
    userInfo?: { provider: string; phase: string };
  };

  it('names the provider failure from the code and the errorProvider field', () => {
    const failed = pipelineFailureError({
      ...base,
      error: 'STT_PROVIDER_FAILED: boom (execution provider nnapi)',
      errorCode: 'STT_PROVIDER_FAILED',
      errorProvider: 'coreml',
    }) as Failed;
    expect(failed.code).toBe('STT_PROVIDER_FAILED');
    // The field decides; the text is never read.
    expect(failed.userInfo).toEqual({ provider: 'coreml', phase: 'run' });
  });

  it('reports an unknown provider when native sent the code without one', () => {
    const failed = pipelineFailureError({
      ...base,
      error: 'DIARIZATION_PROVIDER_FAILED: boom (execution provider nnapi)',
      errorCode: 'DIARIZATION_PROVIDER_FAILED',
    }) as Failed;
    expect(failed.code).toBe('DIARIZATION_PROVIDER_FAILED');
    expect(failed.userInfo).toEqual({ provider: 'unknown', phase: 'run' });
  });

  it('does not turn text into a provider failure without the code', () => {
    const failed = pipelineFailureError({
      ...base,
      error: 'STT_PROVIDER_FAILED: boom (execution provider coreml)',
      errorCode: 'STT_TRANSCRIBE_FAILED',
    }) as Failed;
    expect(failed.code).toBe('STT_TRANSCRIBE_FAILED');
    expect(failed.userInfo).toBeUndefined();
  });

  it('keeps out of memory and other module codes', () => {
    const oom = pipelineFailureError({
      ...base,
      error: 'Decode failed: std::bad_alloc',
      errorCode: 'STT_OUT_OF_MEMORY',
    }) as Error & { code: string; userInfo?: unknown };
    expect(oom.code).toBe('STT_OUT_OF_MEMORY');
    expect(oom.userInfo).toBeUndefined();

    const other = pipelineFailureError({
      ...base,
      error: 'x',
      errorCode: null,
    }) as Error & { code: string };
    expect(other.code).toBe('PIPELINE_FAILED');
  });
});
