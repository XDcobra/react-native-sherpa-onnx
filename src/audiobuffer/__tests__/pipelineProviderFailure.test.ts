jest.mock('react-native', () => ({
  NativeEventEmitter: jest.fn(),
  NativeModules: { SherpaOnnx: {} },
}));

import { providerFailure } from '../streamingPipelineCompletion';
import { pipelineFailureError } from '../streamingPipelineControl';

describe('streaming pipeline provider failures', () => {
  it('reads the code and the provider of a worker that failed off cpu', () => {
    expect(
      providerFailure(
        'STT_PROVIDER_FAILED: Non-zero status code returned while running node (execution provider coreml)'
      )
    ).toEqual({ code: 'STT_PROVIDER_FAILED', provider: 'coreml' });
  });

  it('leaves other worker errors to PIPELINE_FAILED', () => {
    expect(providerFailure('Failed to commit text segment: x')).toBeUndefined();
    expect(providerFailure('stt_provider_failed: lower case')).toBeUndefined();
  });
});

describe('pipelineFailureError', () => {
  const base = {
    pipelineId: 'p1',
    reason: 'error' as const,
    chunksProcessed: 0,
    unitsRead: 0,
    unitsWritten: 0,
  };

  it('names the provider failure from the text and the code', () => {
    const fromText = pipelineFailureError({
      ...base,
      error: 'STT_PROVIDER_FAILED: boom (execution provider coreml)',
      errorCode: 'STT_TRANSCRIBE_FAILED',
    }) as Error & { code: string; userInfo?: { provider: string } };
    expect(fromText.code).toBe('STT_PROVIDER_FAILED');
    expect(fromText.userInfo).toEqual({ provider: 'coreml', phase: 'run' });

    const fromCode = pipelineFailureError({
      ...base,
      error: 'inference failed (execution provider nnapi)',
      errorCode: 'DIARIZATION_PROVIDER_FAILED',
    }) as Error & { code: string; userInfo?: { provider: string } };
    expect(fromCode.code).toBe('DIARIZATION_PROVIDER_FAILED');
    expect(fromCode.userInfo).toEqual({ provider: 'nnapi', phase: 'run' });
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
