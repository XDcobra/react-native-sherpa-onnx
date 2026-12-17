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

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'off_audio',
}));

jest.mock('../../textbuffer/ids', () => ({
  ...jest.requireActual('../../textbuffer/ids'),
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
}));

jest.mock('../../segmentbuffer/ids', () => ({
  ...jest.requireActual('../../segmentbuffer/ids'),
  resolveOfflineSegmentBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'seg_off',
}));

jest.mock('../customConfig', () => ({
  ...jest.requireActual('../customConfig'),
  resolveAlignmentCustomConfigPaths: jest.fn(async () => ({
    model: '/c/model.onnx',
    vocab: '/c/vocab.json',
  })),
}));

jest.mock('../alignTextToAudio', () => ({
  ...jest.requireActual('../alignTextToAudio'),
  runAlignTextToAudio: jest.fn().mockResolvedValue({
    outputSegmentBufferId: 'seg_out',
    segmentsWritten: 1,
  }),
}));

jest.mock('../resolveAlignmentOnnxPath', () => ({
  ...jest.requireActual('../resolveAlignmentOnnxPath'),
  profileWithVocabRomanizer: jest.fn(async () => ({ sentinel: 'profile' })),
}));

jest.mock('../../utils', () => ({
  resolveBundledAssetPath: jest.fn().mockResolvedValue('/tmp/alignment-model'),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createAlignment } from '../engine';
import { runAlignTextToAudio } from '../alignTextToAudio';
import { profileWithVocabRomanizer } from '../resolveAlignmentOnnxPath';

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

    // One native call: the detection is the init's (no detect-then-init round trip).
    expect(native.initializeAlignment).toHaveBeenCalledTimes(1);
    expect(native.initializeAlignment).toHaveBeenCalledWith(engine.instanceId, {
      initMode: 'auto',
      modelDir: '/m',
      provider: 'coreml\ncpu',
      numThreads: 3,
    });
    expect(
      (SherpaOnnx as unknown as { detectAlignmentModel: jest.Mock })
        .detectAlignmentModel
    ).not.toHaveBeenCalled();
    expect(engine.executionProvider).toBe('cpu');
    expect(engine.providerAttempts).toHaveLength(1);
  });

  it('builds the profile from the vocabPath of the init result and hands it to the run', async () => {
    native.initializeAlignment.mockResolvedValueOnce({
      instanceId: 'x',
      hasModel: true,
      vocabPath: '/m/detected/vocab.json',
      executionProvider: 'cpu',
      providerAttempts: [],
    });
    const engine = await createAlignment({
      model: { modelSource: { kind: 'fs', path: '/m' } },
    });
    expect(profileWithVocabRomanizer).toHaveBeenCalledWith(
      '/m',
      '/m/detected/vocab.json'
    );
    await engine.alignTextToAudio('txt', 'aud', 'seg', {
      mode: 'accurate',
    } as never);
    expect(runAlignTextToAudio).toHaveBeenCalledWith(
      expect.objectContaining({
        instanceId: engine.instanceId,
        profile: { sentinel: 'profile' },
      }),
      'txt',
      'aud',
      'seg',
      expect.anything()
    );
  });

  it('sends the quantization of an auto model and the paths of a custom model to the native init', async () => {
    native.initializeAlignment.mockResolvedValue({
      instanceId: 'x',
      hasModel: true,
      executionProvider: 'cpu',
      providerAttempts: [],
    });
    const auto = await createAlignment({
      model: {
        modelSource: { kind: 'fs', path: '/m' },
        quantization: 'int8',
      },
    });
    expect(native.initializeAlignment).toHaveBeenLastCalledWith(
      auto.instanceId,
      { initMode: 'auto', modelDir: '/m', quantization: 'int8' }
    );
    const custom = await createAlignment({
      model: {
        initMode: 'custom',
        modelType: 'wav2vec2',
        customConfig: {
          model: { kind: 'fs', path: '/c/model.onnx' },
          vocab: { kind: 'fs', path: '/c/vocab.json' },
        },
      },
    });
    expect(native.initializeAlignment).toHaveBeenLastCalledWith(
      custom.instanceId,
      {
        initMode: 'custom',
        modelType: 'wav2vec2',
        modelPaths: { model: '/c/model.onnx', vocab: '/c/vocab.json' },
      }
    );
  });

  it('forwards the scalar values to the native resolve unchanged (numThreads and provider rules are native)', async () => {
    native.initializeAlignment.mockRejectedValueOnce(
      Object.assign(new Error('option numThreads'), {
        code: 'ALIGNMENT_INVALID_ARGUMENT',
      })
    );
    await expect(
      createAlignment({
        model: {
          modelSource: { kind: 'fs', path: '/m' },
          numThreads: 1.5,
        },
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_INVALID_ARGUMENT' });
    expect(native.initializeAlignment).toHaveBeenCalledWith(
      expect.any(String),
      { initMode: 'auto', modelDir: '/m', numThreads: 1.5 }
    );
    // A value of the wrong type never reaches the native init (iOS codegen would drop it).
    native.initializeAlignment.mockClear();
    await expect(
      createAlignment({
        model: {
          modelSource: { kind: 'fs', path: '/m' },
          numThreads: '2',
        } as never,
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_INVALID_ARGUMENT' });
    expect(native.initializeAlignment).not.toHaveBeenCalled();
  });

  it('rejects an instance busy answer of the native init as ALIGNMENT_INSTANCE_BUSY without a retry or destroy', async () => {
    native.initializeAlignment.mockRejectedValueOnce(
      Object.assign(new Error('busy'), { code: 'ALIGNMENT_INSTANCE_BUSY' })
    );
    await expect(createAlignment()).rejects.toMatchObject({
      code: 'ALIGNMENT_INSTANCE_BUSY',
    });
    // The busy engine is not ours to free: no second init, no destroy of the id.
    expect(native.initializeAlignment).toHaveBeenCalledTimes(1);
    expect(native.destroyAlignment).not.toHaveBeenCalled();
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
