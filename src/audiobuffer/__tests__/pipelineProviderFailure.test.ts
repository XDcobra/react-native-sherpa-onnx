jest.mock('react-native', () => ({
  NativeEventEmitter: jest.fn(),
  NativeModules: { SherpaOnnx: {} },
}));

import { providerFailure } from '../streamingPipelineCompletion';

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
