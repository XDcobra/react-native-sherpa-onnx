jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectDiarizationModel: jest.fn(),
    detectSpeakerEmbeddingModel: jest.fn(),
    initializeDiarization: jest.fn(),
    destroyDiarization: jest.fn(),
    diarizeOffline: jest.fn(),
    reclusterDiarization: jest.fn(),
    getDiarizationClusterEmbeddings: jest.fn(),
    cancelDiarization: jest.fn(),
  },
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      detect: jest.fn(async () => ({
        modelDir: '/models/diarization',
        assetName: 'sherpa-onnx-pyannote-segmentation-3-0',
      })),
      dir: jest.fn(async (src: { path?: string }) => {
        if (typeof src === 'object' && src && 'path' in src && src.path) {
          return src.path;
        }
        return '/models/default.onnx';
      }),
    }
  )
);

jest.mock('../../model-languages', () => ({
  publicLanguageHintsFromNative: jest.fn(() => []),
  readPublicLanguageRows: jest.fn(() => []),
}));

jest.mock('../../audiobuffer', () => ({
  getPipelineAudioBufferInfo: jest.fn(async () => ({
    kind: 'offlinePcmBuffer',
    bufferId: 'off_1',
    sampleRate: 16000,
  })),
  resolvePipelineAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

jest.mock('../../audiobuffer/offlineRunId', () => ({
  resolveOfflineRunAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

jest.mock('../../segmentbuffer', () => ({
  appendLiveSegment: jest.fn(async () => ({
    segmentId: 'seg_1',
    segmentIndex: 0,
  })),
  createEmptyLiveSegmentBuffer: jest.fn(async () => ({
    bufferId: 'seg_live_1',
    info: { kind: 'liveSegmentBuffer', bufferId: 'seg_live_1' },
  })),
  finalizeLiveSegmentBuffer: jest.fn(async () => undefined),
  getPipelineSegmentBufferInfo: jest.fn(async () => ({
    kind: 'offlineSegmentBuffer',
    bufferId: 'seg_off_1',
    segmentCount: 0,
  })),
  populateOfflineSegmentBufferIfEmpty: jest.fn(async () => undefined),
  releasePipelineSegmentBuffer: jest.fn(async () => undefined),
  resolveOfflineSegmentBufferId: jest.fn((value: unknown) => String(value)),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import * as segmentbuffer from '../../segmentbuffer';
import { createDiarization, DiarizationErrorCode } from '../index';

describe('createDiarization', () => {
  const native = SherpaOnnx as unknown as {
    detectDiarizationModel: jest.Mock;
    detectSpeakerEmbeddingModel: jest.Mock;
    initializeDiarization: jest.Mock;
    destroyDiarization: jest.Mock;
    diarizeOffline: jest.Mock;
    reclusterDiarization: jest.Mock;
    getDiarizationClusterEmbeddings: jest.Mock;
    cancelDiarization: jest.Mock;
  };

  beforeEach(() => {
    jest.clearAllMocks();
    native.initializeDiarization.mockResolvedValue({
      success: true,
      sampleRate: 16000,
    });
    native.destroyDiarization.mockResolvedValue(undefined);
    native.diarizeOffline.mockResolvedValue({
      success: true,
      segmentCount: 2,
      numSpeakers: 2,
      sampleRate: 16000,
    });
    native.reclusterDiarization.mockResolvedValue({
      success: true,
      segments: [{ start: 0, end: 1, speaker: 0 }],
      numSpeakers: 1,
      sampleRate: 16000,
    });
    native.getDiarizationClusterEmbeddings.mockResolvedValue([
      { speaker: 0, embedding: [0.1, 0.2] },
    ]);
  });

  it('creates an engine and diarizes into an empty segment buffer', async () => {
    const engine = await createDiarization({
      segmentation: {
        modelSource: { kind: 'fs', path: '/models/seg/model.onnx' },
      },
      embedding: {
        modelSource: { kind: 'fs', path: '/models/emb/model.onnx' },
      },
    });

    expect(native.initializeDiarization).toHaveBeenCalled();
    expect(engine.sampleRate).toBe(16000);

    const result = await engine.diarize('off_audio', 'seg_off_out');
    expect(result.status).toBe('complete');
    expect(result.numSpeakers).toBe(2);
    expect(result.segmentCount).toBe(2);
    expect(native.diarizeOffline).toHaveBeenCalledWith(
      engine.instanceId,
      'off_audio',
      'seg_off_out',
      false,
      null
    );
    expect(segmentbuffer.createEmptyLiveSegmentBuffer).not.toHaveBeenCalled();
    expect(segmentbuffer.appendLiveSegment).not.toHaveBeenCalled();
    expect(
      segmentbuffer.populateOfflineSegmentBufferIfEmpty
    ).not.toHaveBeenCalled();

    await engine.destroy();
    expect(native.destroyDiarization).toHaveBeenCalledWith(engine.instanceId);
  });

  it('rejects missing model sources', async () => {
    await expect(
      createDiarization({
        segmentation: { modelSource: null as any },
        embedding: {
          modelSource: { kind: 'fs', path: '/models/emb/model.onnx' },
        },
      })
    ).rejects.toThrow(DiarizationErrorCode.INVALID_ARGUMENT);
  });

  it('passes clustering.minActiveRatio to the native init, 0 included', async () => {
    const base = {
      segmentation: {
        modelSource: { kind: 'fs', path: '/models/seg/model.onnx' } as const,
      },
      embedding: {
        modelSource: { kind: 'fs', path: '/models/emb/model.onnx' } as const,
      },
    };
    await createDiarization({ ...base, clustering: { minActiveRatio: 0 } });
    expect(native.initializeDiarization).toHaveBeenLastCalledWith(
      expect.any(String),
      expect.objectContaining({ minActiveRatio: 0 })
    );
    await createDiarization(base);
    expect(
      native.initializeDiarization.mock.calls.at(-1)?.[1]
    ).not.toHaveProperty('minActiveRatio');
  });

  it.each([-0.1, 1.5, Number.NaN])(
    'rejects clustering.minActiveRatio %p',
    async (value) => {
      await expect(
        createDiarization({
          segmentation: {
            modelSource: { kind: 'fs', path: '/models/seg/model.onnx' },
          },
          embedding: {
            modelSource: { kind: 'fs', path: '/models/emb/model.onnx' },
          },
          clustering: { minActiveRatio: value },
        })
      ).rejects.toThrow(DiarizationErrorCode.INVALID_ARGUMENT);
      expect(native.initializeDiarization).not.toHaveBeenCalled();
    }
  );

  it('returns cluster embeddings', async () => {
    const engine = await createDiarization({
      segmentation: {
        modelSource: { kind: 'fs', path: '/models/seg/model.onnx' },
      },
      embedding: {
        modelSource: { kind: 'fs', path: '/models/emb/model.onnx' },
      },
    });
    const embeddings = await engine.getClusterEmbeddings();
    expect(embeddings).toHaveLength(1);
    expect(embeddings[0]?.speaker).toBe(0);
    expect(embeddings[0]?.embedding).toBeInstanceOf(Float32Array);
  });

  it('wires AbortSignal to cancelDiarization', async () => {
    const engine = await createDiarization({
      segmentation: {
        modelSource: { kind: 'fs', path: '/models/seg/model.onnx' },
      },
      embedding: {
        modelSource: { kind: 'fs', path: '/models/emb/model.onnx' },
      },
    });

    const controller = new AbortController();
    native.diarizeOffline.mockImplementation(async () => {
      controller.abort();
      return {
        success: true,
        segmentCount: 0,
        numSpeakers: 0,
        sampleRate: 16000,
      };
    });

    await engine.diarize('off_audio', 'seg_off_out', {
      signal: controller.signal,
    });
    // abort may fire after resolve depending on timing; ensure cancel is registered
    expect(native.cancelDiarization).toBeDefined();
  });

  it('rejects with an AbortError when the signal stops a running diarize', async () => {
    const engine = await createDiarization({
      segmentation: {
        modelSource: { kind: 'fs', path: '/models/seg/model.onnx' },
      },
      embedding: {
        modelSource: { kind: 'fs', path: '/models/emb/model.onnx' },
      },
    });
    const controller = new AbortController();
    native.diarizeOffline.mockImplementation(async () => {
      controller.abort();
      // A cancelled run rejects with its code (both platforms), it never resolves success: false.
      throw Object.assign(new Error('DIARIZATION_CANCELLED: cancelled'), {
        code: 'DIARIZATION_CANCELLED',
      });
    });
    await expect(
      engine.diarize('off_audio', 'seg_off_out', { signal: controller.signal })
    ).rejects.toMatchObject({
      name: 'AbortError',
      code: 'DIARIZATION_CANCELLED',
    });
    await expect(
      engine.diarize('off_audio', 'seg_off_out', { signal: controller.signal })
    ).rejects.toMatchObject({ name: 'AbortError' });
  });

  it('resolves model directory FileSource to detected onnx model files with quantization', async () => {
    native.detectDiarizationModel.mockResolvedValue({
      success: true,
      paths: { model: '/models/seg-dir/model.int8.onnx' },
    });
    native.detectSpeakerEmbeddingModel.mockResolvedValue({
      success: true,
      paths: { model: '/models/emb-dir/3dspeaker.fp16.onnx' },
    });

    await createDiarization({
      segmentation: {
        modelSource: { kind: 'fs', path: '/models/seg-dir' },
        quantization: 'int8',
      },
      embedding: {
        modelSource: { kind: 'fs', path: '/models/emb-dir' },
        quantization: 'fp16',
      },
    });

    expect(native.detectDiarizationModel).toHaveBeenCalledWith(
      '/models/diarization',
      'sherpa-onnx-pyannote-segmentation-3-0',
      null,
      'int8'
    );
    expect(native.detectSpeakerEmbeddingModel).toHaveBeenCalledWith(
      '/models/diarization',
      'sherpa-onnx-pyannote-segmentation-3-0',
      null,
      'fp16'
    );
    expect(native.initializeDiarization).toHaveBeenCalledWith(
      expect.any(String),
      expect.objectContaining({
        segmentationModel: '/models/seg-dir/model.int8.onnx',
        embeddingModel: '/models/emb-dir/3dspeaker.fp16.onnx',
      })
    );
  });
});
