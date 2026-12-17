jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/tmp/alignment-model/model.onnx' },
    }),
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

jest.mock('../../audiobuffer/offlineRunId', () => ({
  resolveOfflineRunAudioBufferId: (source: unknown) =>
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

jest.mock('../../utils', () => ({
  resolveBundledAssetPath: jest.fn().mockResolvedValue('/tmp/alignment-model'),
}));

jest.mock('../../detect', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn().mockResolvedValue('/tmp/alignment-model'),
    }
  )
);

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createAlignment } from '../engine';

const MODEL = {
  modelSource: { kind: 'fs', path: '/tmp/model' },
} as const;

describe('AlignmentEngine options validation', () => {
  const native = SherpaOnnx as unknown as {
    initializeAlignment: jest.Mock;
    alignOfflineTextToAudio: jest.Mock;
  };

  beforeEach(() => {
    jest.clearAllMocks();
  });

  it('emits ALIGNMENT_INVALID_ARGUMENT for unknown mode', async () => {
    const engine = await createAlignment();

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'unknown',
      } as any)
    ).rejects.toMatchObject({ code: 'ALIGNMENT_INVALID_ARGUMENT' });
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('createAlignment rejects ALIGNMENT_MODEL_PATH_INVALID for a non-FileSource modelSource', async () => {
    await expect(
      createAlignment({ model: { modelSource: '/tmp/model' } as any })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_MODEL_PATH_INVALID' });
    expect(native.initializeAlignment).not.toHaveBeenCalled();
  });

  it('createAlignment rejects ALIGNMENT_MODEL_PATH_INVALID for custom mode with invalid customConfig', async () => {
    await expect(
      createAlignment({
        model: {
          initMode: 'custom',
          modelType: 'wav2vec2',
          customConfig: { model: '/tmp/model.onnx' },
        } as any,
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_MODEL_PATH_INVALID' });
    expect(native.initializeAlignment).not.toHaveBeenCalled();
  });

  it('createAlignment rejects ALIGNMENT_MODEL_PATH_INVALID for custom mode with wrong modelType', async () => {
    await expect(
      createAlignment({
        model: {
          initMode: 'custom',
          modelType: 'other',
          customConfig: { model: { kind: 'fs', path: '/tmp/model.onnx' } },
        } as any,
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_MODEL_PATH_INVALID' });
    expect(native.initializeAlignment).not.toHaveBeenCalled();
  });

  it('createAlignment rejects a numThreads of the wrong type before any native call', async () => {
    for (const numThreads of ['2', true, {}]) {
      await expect(
        createAlignment({
          model: {
            modelSource: { kind: 'fs', path: '/tmp/model' },
            numThreads,
          } as any,
        })
      ).rejects.toMatchObject({ code: 'ALIGNMENT_INVALID_ARGUMENT' });
    }
    expect(native.initializeAlignment).not.toHaveBeenCalled();
  });

  it('an accurate call on an engine without a model throws ALIGNMENT_MODEL_MISSING', async () => {
    const engine = await createAlignment();

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'accurate',
        segmentation: { mode: 'off' },
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_MODEL_MISSING' });
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('proportional, estimated and vad work on an engine without a model', async () => {
    const engine = await createAlignment();

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'proportional',
      })
    ).resolves.toMatchObject({ segmentsWritten: 1 });
    expect(native.alignOfflineTextToAudio).toHaveBeenCalledTimes(1);
  });

  it.each([
    [
      'ALIGNMENT_PROVIDER_FAILED',
      { provider: 'coreml', phase: 'init', attempts: [] },
    ],
    ['ALIGNMENT_INIT_FAILED', { attempts: [] }],
    ['ALIGNMENT_OUT_OF_MEMORY', { attempts: [] }],
  ])(
    'passes the native init rejection %s (code and userInfo) through createAlignment',
    async (code, userInfo) => {
      const failure = Object.assign(new Error(`${code}: x`), {
        code,
        userInfo,
      });
      native.initializeAlignment.mockRejectedValueOnce(failure);

      await expect(
        createAlignment({
          model: { modelSource: { kind: 'fs', path: '/tmp/model' } },
        })
      ).rejects.toBe(failure);
    }
  );

  it('emits ALIGNMENT_GRANULARITY_INVALID for disallowed granularity', async () => {
    const engine = await createAlignment();

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'proportional',
        granularity: 'character',
      } as any)
    ).rejects.toMatchObject({ code: 'ALIGNMENT_GRANULARITY_INVALID' });
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('emits ALIGNMENT_INVALID_ARGUMENT for non-function onProgress', async () => {
    const engine = await createAlignment();

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'proportional',
        onProgress: 123 as any,
      } as any)
    ).rejects.toMatchObject({ code: 'ALIGNMENT_INVALID_ARGUMENT' });
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('emits ALIGNMENT_ASR_HYPOTHESIS_MISSING when asrMediated omits hypothesis buffer', async () => {
    const engine = await createAlignment({ model: MODEL });

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'accurate',
        granularity: 'word',
        segmentation: {
          mode: 'auto',
          anchorSegmentBuffer: 'seg_anchor',
          mappingStrategy: 'asr_mediated',
        } as any,
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_ASR_HYPOTHESIS_MISSING' });
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('emits ALIGNMENT_INVALID_ARGUMENT when chunkedForcedCtc incorrectly passes asr config', async () => {
    const engine = await createAlignment({ model: MODEL });

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'accurate',
        granularity: 'word',
        segmentation: {
          mode: 'auto',
          anchorSegmentBuffer: 'seg_anchor',
          mappingStrategy: 'chunked_forced_ctc',
          asr: { hypothesisTextBuffer: 'txt_hyp' },
        } as any,
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_INVALID_ARGUMENT' });
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('emits ALIGNMENT_DESTROYED after destroy()', async () => {
    const engine = await createAlignment({ model: MODEL });
    await engine.destroy();

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'proportional',
        granularity: 'word',
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_DESTROYED' });
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('passes through ALIGNMENT_NOT_IMPLEMENTED from native bridge', async () => {
    const engine = await createAlignment({ model: MODEL });
    native.alignOfflineTextToAudio.mockRejectedValueOnce(
      Object.assign(
        new Error('ALIGNMENT_NOT_IMPLEMENTED: row not implemented natively'),
        {
          code: 'ALIGNMENT_NOT_IMPLEMENTED',
        }
      )
    );

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'accurate',
        granularity: 'word',
        segmentation: { mode: 'off' },
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_NOT_IMPLEMENTED' });
  });

  it('rejects segmentation.mode=manual with SEGMENTATION_POLICY_INVALID', async () => {
    const engine = await createAlignment({ model: MODEL });

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_off', {
        mode: 'accurate',
        granularity: 'word',
        segmentation: {
          mode: 'manual',
        } as any,
      })
    ).rejects.toThrow(
      'SEGMENTATION_POLICY_INVALID: alignment does not support segmentation.mode=manual'
    );
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });
});
