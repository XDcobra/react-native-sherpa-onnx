jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment/model.onnx' },
    }),
    alignOfflineTextToAudio: jest.fn().mockResolvedValue({
      outputSegmentBufferId: 'seg_out',
      segmentsWritten: 3,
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
  getOfflineSegmentBufferSegments: jest.fn(),
  resolveOfflineSegmentBufferId: (source: unknown) =>
    typeof source === 'string'
      ? source
      : (source as { bufferId?: string })?.bufferId ?? 'seg_off',
}));

jest.mock('../../utils', () => ({
  resolveBundledAssetPath: jest.fn().mockResolvedValue('/resolved/alignment'),
}));

jest.mock('../../detect', () => ({
  resolveFileSourceForModelInit: jest
    .fn()
    .mockResolvedValue('/resolved/alignment'),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createAlignment } from '../engine';

describe('AlignmentEngine rows 1/2/3/5 parity', () => {
  const native = SherpaOnnx as unknown as {
    alignOfflineTextToAudio: jest.Mock;
  };
  const segmentBuffer = jest.requireMock('../../segmentbuffer') as {
    getOfflineSegmentBufferSegments: jest.Mock;
  };

  beforeEach(() => {
    jest.clearAllMocks();
    segmentBuffer.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        segmentId: 'seg_anchor_0',
        kind: 'speech',
        startSample: 0,
        endSample: 3200,
        sampleRate: 16000,
        startMs: 0,
        endMs: 200,
      },
    ]);
  });

  it('routes proportional mode unchanged', async () => {
    const engine = createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'proportional',
      granularity: 'word',
      language: 'en',
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      'txt_off',
      'off_audio',
      'seg_out',
      'proportional',
      'word',
      { language: 'en' }
    );

    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        fraction: 0,
        currentSegmentDurationUs: 0,
      })
    );

    const progressCallOrder = onProgress.mock.invocationCallOrder[0];
    const nativeCallOrder =
      native.alignOfflineTextToAudio.mock.invocationCallOrder[0];
    expect(progressCallOrder).toBeDefined();
    expect(nativeCallOrder).toBeDefined();
    expect(progressCallOrder!).toBeLessThan(nativeCallOrder!);
  });

  it('routes estimated mode unchanged', async () => {
    const engine = createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'estimated',
      granularity: 'sentence',
      chunks: {
        sampleRate: 16000,
        segmentSampleCounts: [3.2, -2, 7.1],
      },
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      'txt_off',
      'off_audio',
      'seg_out',
      'estimated',
      'sentence',
      {
        segmentSampleCounts: [3, 0, 7],
        chunks: {
          sampleRate: 16000,
          segmentSampleCounts: [3, 0, 7],
        },
      }
    );

    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        fraction: 0,
        currentSegmentDurationUs: 0,
      })
    );

    const progressCallOrder = onProgress.mock.invocationCallOrder[0];
    const nativeCallOrder =
      native.alignOfflineTextToAudio.mock.invocationCallOrder[0];
    expect(progressCallOrder).toBeDefined();
    expect(nativeCallOrder).toBeDefined();
    expect(progressCallOrder!).toBeLessThan(nativeCallOrder!);
  });

  it('routes accurate mode without segmentation unchanged', async () => {
    const engine = createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'accurate',
      granularity: 'character',
      language: 'en',
      modelSource: { kind: 'fs', path: '/models/alignment' },
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      'txt_off',
      'off_audio',
      'seg_out',
      'accurate',
      'character',
      {
        modelPath: '/resolved/alignment/model.onnx',
        language: 'en',
      }
    );

    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        fraction: 0,
        currentSegmentDurationUs: 0,
      })
    );

    const progressCallOrder = onProgress.mock.invocationCallOrder[0];
    const nativeCallOrder =
      native.alignOfflineTextToAudio.mock.invocationCallOrder[0];
    expect(progressCallOrder).toBeDefined();
    expect(nativeCallOrder).toBeDefined();
    expect(progressCallOrder!).toBeLessThan(nativeCallOrder!);
  });

  it('forwards accurate provider to native options', async () => {
    const engine = createAlignment();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'accurate',
      granularity: 'word',
      modelSource: { kind: 'fs', path: '/models/alignment' },
      provider: 'nnapi',
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      'txt_off',
      'off_audio',
      'seg_out',
      'accurate',
      'word',
      {
        modelPath: '/resolved/alignment/model.onnx',
        provider: 'nnapi',
      }
    );
  });

  it('forwards accurate numThreads to native options', async () => {
    const engine = createAlignment();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'accurate',
      granularity: 'word',
      modelSource: { kind: 'fs', path: '/models/alignment' },
      numThreads: 2,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      'txt_off',
      'off_audio',
      'seg_out',
      'accurate',
      'word',
      {
        modelPath: '/resolved/alignment/model.onnx',
        numThreads: 2,
      }
    );
  });

  it('routes vad mode unchanged', async () => {
    const engine = createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'vad',
      granularity: 'word',
      segmentation: {
        source: 'vad',
        segmentBuffer: 'seg_anchor',
      },
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      'txt_off',
      'off_audio',
      'seg_out',
      'vad',
      'word',
      {
        segmentationSource: 'vad',
        segmentationBufferId: 'seg_anchor',
      }
    );

    expect(onProgress).toHaveBeenCalledTimes(1);
    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        fraction: 0,
        currentSegmentDurationUs: 0,
      })
    );

    const progressCallOrder = onProgress.mock.invocationCallOrder[0];
    const nativeCallOrder =
      native.alignOfflineTextToAudio.mock.invocationCallOrder[0];
    expect(progressCallOrder).toBeDefined();
    expect(nativeCallOrder).toBeDefined();
    expect(progressCallOrder!).toBeLessThan(nativeCallOrder!);
  });

  it('reports sessionCreated from the native result, false when it is absent', async () => {
    const engine = createAlignment();
    const options = {
      mode: 'proportional' as const,
      granularity: 'sentence' as const,
    };
    native.alignOfflineTextToAudio
      .mockResolvedValueOnce({
        outputSegmentBufferId: 'seg_out',
        segmentsWritten: 1,
        sessionCreated: true,
      })
      .mockResolvedValueOnce({
        outputSegmentBufferId: 'seg_out',
        segmentsWritten: 1,
        sessionCreated: false,
      })
      .mockResolvedValueOnce({
        outputSegmentBufferId: 'seg_out',
        segmentsWritten: 1,
      });
    const results = [];
    for (let i = 0; i < 3; i++) {
      results.push(
        await engine.alignTextToAudio(
          'txt_off',
          'off_audio',
          'seg_out',
          options
        )
      );
    }
    expect(results.map((r) => r.sessionCreated)).toEqual([true, false, false]);
  });

  it('does not emit progress for vad when there are no speech anchors', async () => {
    const engine = createAlignment();
    const onProgress = jest.fn();

    segmentBuffer.getOfflineSegmentBufferSegments.mockResolvedValueOnce([]);

    await expect(
      engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
        mode: 'vad',
        granularity: 'word',
        segmentation: {
          source: 'vad',
          segmentBuffer: 'seg_anchor',
        },
        onProgress,
      })
    ).resolves.toEqual({
      outputSegmentBufferId: 'seg_out',
      segmentsWritten: 0,
      sessionCreated: false,
    });

    expect(onProgress).not.toHaveBeenCalled();
    expect(native.alignOfflineTextToAudio).not.toHaveBeenCalled();
  });

  it('does not pass onProgress into native options payload', async () => {
    const engine = createAlignment();
    const onProgress = jest.fn();

    await engine.alignTextToAudio('txt_off', 'off_audio', 'seg_out', {
      mode: 'proportional',
      granularity: 'word',
      onProgress,
    });

    expect(native.alignOfflineTextToAudio).toHaveBeenCalledWith(
      'txt_off',
      'off_audio',
      'seg_out',
      'proportional',
      'word',
      {}
    );
  });
});
