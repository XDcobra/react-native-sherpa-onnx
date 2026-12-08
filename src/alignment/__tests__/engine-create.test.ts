jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment/model.onnx' },
    }),
    initializeAlignment: jest.fn().mockResolvedValue({
      instanceId: 'alignment_x',
      hasModel: false,
    }),
    destroyAlignment: jest.fn().mockResolvedValue(undefined),
    alignOfflineTextToAudio: jest.fn().mockResolvedValue({
      outputSegmentBufferId: 'seg_out',
      segmentsWritten: 1,
    }),
  },
}));

jest.mock('../../audiobuffer', () => ({
  resolvePipelineAudioBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'off_audio',
}));

jest.mock('../../textbuffer', () => ({
  resolvePipelineTextBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'txt_off',
}));

jest.mock('../../segmentbuffer', () => ({
  getOfflineSegmentBufferSegments: jest.fn().mockResolvedValue([
    {
      segmentId: 'seg_anchor_0',
      kind: 'speech',
      startSample: 0,
      endSample: 3200,
      sampleRate: 16000,
      startMs: 0,
      endMs: 200,
    },
  ]),
  resolveOfflineSegmentBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'seg_off',
}));

jest.mock('../../utils', () => ({
  resolveBundledAssetPath: jest.fn().mockResolvedValue('/tmp/alignment-model'),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createAlignment } from '../engine';

describe('createAlignment', () => {
  beforeEach(() => {
    jest.clearAllMocks();
  });

  const native = SherpaOnnx as unknown as {
    initializeAlignment: jest.Mock;
    destroyAlignment: jest.Mock;
  };

  it('returns an engine with the required methods', async () => {
    const engine = await createAlignment();

    expect(typeof engine.alignTextToAudio).toBe('function');
    expect(typeof engine.destroy).toBe('function');
    expect(engine.instanceId).toMatch(/^alignment_[a-z0-9]+_\d+$/);
  });

  it('creates an engine without a model natively with no model fields', async () => {
    const engine = await createAlignment();

    expect(native.initializeAlignment).toHaveBeenCalledWith(
      engine.instanceId,
      {}
    );
    expect(engine.executionProvider).toBeUndefined();
    expect(engine.providerAttempts).toEqual([]);
  });

  it('loads the model once at create and sends its path, provider and threads', async () => {
    native.initializeAlignment.mockResolvedValueOnce({
      instanceId: 'x',
      hasModel: true,
      executionProvider: 'cpu',
      providerAttempts: [
        { provider: 'cpu', outcome: 'created', durationMs: 5 },
      ],
    });
    const engine = await createAlignment({
      model: {
        modelSource: { kind: 'fs', path: '/m' },
        provider: ['coreml', 'cpu'],
        numThreads: 3,
      },
    });

    expect(native.initializeAlignment).toHaveBeenCalledTimes(1);
    expect(native.initializeAlignment).toHaveBeenCalledWith(engine.instanceId, {
      modelPath: '/resolved/alignment/model.onnx',
      provider: 'coreml\ncpu',
      numThreads: 3,
    });
    expect(engine.executionProvider).toBe('cpu');
    expect(engine.providerAttempts).toHaveLength(1);
  });

  it('rejects an invalid provider before model detection and any native call', async () => {
    const detect = (
      SherpaOnnx as unknown as { detectAlignmentModel: jest.Mock }
    ).detectAlignmentModel;

    await expect(
      createAlignment({
        model: { modelSource: { kind: 'fs', path: '/m' }, provider: '' },
      })
    ).rejects.toMatchObject({ code: 'PROVIDER_INVALID_REQUEST' });
    expect(detect).not.toHaveBeenCalled();
    expect(native.initializeAlignment).not.toHaveBeenCalled();
  });

  it('gives every engine its own instance id', async () => {
    const a = await createAlignment();
    const b = await createAlignment();

    expect(a.instanceId).not.toBe(b.instanceId);
  });

  it('never repeats an id after the JS context starts again (a reload)', async () => {
    const before = await createAlignment();
    // A reload loads the module again: its counter starts at 1, the ids still differ.
    let after: string | undefined;
    await jest.isolateModulesAsync(async () => {
      const reloaded = require('../engine') as typeof import('../engine');
      after = (await reloaded.createAlignment()).instanceId;
    });

    expect(after).toMatch(/^alignment_[a-z0-9]+_1$/);
    expect(after).not.toBe(before.instanceId);
    expect(after?.replace(/_1$/, '')).not.toBe(
      before.instanceId.replace(/_\d+$/, '')
    );
  });

  it('destroy frees the native engine once and is idempotent', async () => {
    const engine = await createAlignment();

    await expect(engine.destroy()).resolves.toBeUndefined();
    await expect(engine.destroy()).resolves.toBeUndefined();
    expect(native.destroyAlignment).toHaveBeenCalledTimes(1);
    expect(native.destroyAlignment).toHaveBeenCalledWith(engine.instanceId);
  });
});
