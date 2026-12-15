import { buildVadInitBridgeOptions } from '../vadNativeBridge';

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/silero-vad'),
    }
  )
);

jest.mock('../customConfig', () => ({
  resolveVadCustomConfigPaths: jest.fn(async () => ({
    model: '/models/silero_vad.onnx',
  })),
}));

describe('vadNativeBridge', () => {
  it('buildVadInitBridgeOptions maps auto VAD options to bridge map', async () => {
    const bridge = await buildVadInitBridgeOptions({
      modelSource: { kind: 'fs', path: '/models/silero-vad' },
      modelType: 'silero_vad',
      sampleRate: 16000,
      runtimeOptions: {
        sileroVad: {
          scoreThreshold: 0.5,
          minSpeechDurationMs: 200,
          minSilenceDurationMs: 300,
          maxSpeechDurationMs: 1400,
          windowSize: 1024,
        },
      },
      quantization: 'int8',
    });
    // The public names cross unchanged: no rename, no unit change, no duplicate key.
    expect(bridge).toEqual({
      initMode: 'auto',
      modelDir: '/models/silero-vad',
      modelType: 'silero_vad',
      sampleRate: 16000,
      scoreThreshold: 0.5,
      minSpeechDurationMs: 200,
      minSilenceDurationMs: 300,
      maxSpeechDurationMs: 1400,
      windowSize: 1024,
      quantization: 'int8',
    });
  });

  it('buildVadInitBridgeOptions maps custom VAD options to modelPaths', async () => {
    const bridge = await buildVadInitBridgeOptions({
      initMode: 'custom',
      modelType: 'silero_vad',
      customConfig: {
        model: { kind: 'fs', path: '/models/silero_vad.onnx' },
      },
    });
    expect(bridge.initMode).toBe('custom');
    expect(bridge.modelDir).toBeUndefined();
    expect(bridge.modelPaths).toEqual({ model: '/models/silero_vad.onnx' });
    expect(bridge.modelType).toBe('silero_vad');
  });
});
