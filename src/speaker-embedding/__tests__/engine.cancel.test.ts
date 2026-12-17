jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeSpeakerEmbeddingExtractor: jest.fn(),
    destroySpeakerEmbeddingExtractor: jest.fn(),
    computeSpeakerEmbeddingOffline: jest.fn(),
    cancelSpeakerEmbedding: jest.fn(),
  },
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/speaker-embedding'),
    }
  )
);

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createSpeakerEmbeddingEngine } from '../engine';

describe('extractFromOfflineAudio cancel', () => {
  const native = SherpaOnnx as unknown as {
    initializeSpeakerEmbeddingExtractor: jest.Mock;
    destroySpeakerEmbeddingExtractor: jest.Mock;
    computeSpeakerEmbeddingOffline: jest.Mock;
    cancelSpeakerEmbedding: jest.Mock;
  };

  beforeEach(() => {
    jest.clearAllMocks();
    native.initializeSpeakerEmbeddingExtractor.mockResolvedValue({
      success: true,
      dim: 2,
      modelType: 'wespeaker',
    });
    native.destroySpeakerEmbeddingExtractor.mockResolvedValue(null);
    native.cancelSpeakerEmbedding.mockResolvedValue(undefined);
  });

  async function engine() {
    return createSpeakerEmbeddingEngine({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
  }

  it('an already aborted signal rejects without calling native', async () => {
    const e = await engine();
    const controller = new AbortController();
    controller.abort();
    await expect(
      e.extractFromOfflineAudio('off_a', undefined, {
        signal: controller.signal,
      })
    ).rejects.toMatchObject({
      name: 'AbortError',
      code: 'SPEAKER_EMBEDDING_CANCELLED',
    });
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
  });

  it('aborting mid-run cancels the native operation and rejects with AbortError', async () => {
    const e = await engine();
    const controller = new AbortController();
    let rejectNative: (err: unknown) => void = () => {};
    native.computeSpeakerEmbeddingOffline.mockImplementation(
      () =>
        new Promise((_resolve, reject) => {
          rejectNative = reject;
        })
    );
    const pending = e.extractFromOfflineAudio('off_a', undefined, {
      signal: controller.signal,
    });
    const args = native.computeSpeakerEmbeddingOffline.mock.calls[0]!;
    const operationId = args[4] as string;
    expect(typeof operationId).toBe('string');
    expect(operationId.length).toBeGreaterThan(0);

    controller.abort();
    expect(native.cancelSpeakerEmbedding).toHaveBeenCalledWith(operationId);
    rejectNative(
      Object.assign(new Error('SPEAKER_EMBEDDING_CANCELLED: cancelled'), {
        code: 'SPEAKER_EMBEDDING_CANCELLED',
      })
    );
    await expect(pending).rejects.toMatchObject({
      name: 'AbortError',
      code: 'SPEAKER_EMBEDDING_CANCELLED',
    });
  });

  it('a range extract passes the operation id after the range', async () => {
    const e = await engine();
    const controller = new AbortController();
    native.computeSpeakerEmbeddingOffline.mockResolvedValue({
      embedding: [1, 2],
    });
    await e.extractFromOfflineAudio(
      'off_a',
      { startSample: 10, endSample: 20 },
      { signal: controller.signal }
    );
    const args = native.computeSpeakerEmbeddingOffline.mock.calls[0]!;
    expect(args.slice(0, 4)).toEqual([e.instanceId, 'off_a', 10, 20]);
    expect(typeof args[4]).toBe('string');
  });

  it('finishing normally detaches the abort listener', async () => {
    const e = await engine();
    const controller = new AbortController();
    native.computeSpeakerEmbeddingOffline.mockResolvedValue({
      embedding: [1, 2],
    });
    await e.extractFromOfflineAudio('off_a', undefined, {
      signal: controller.signal,
    });
    controller.abort();
    expect(native.cancelSpeakerEmbedding).not.toHaveBeenCalled();
  });

  it('a native error that is not a cancel stays that error', async () => {
    const e = await engine();
    const controller = new AbortController();
    native.computeSpeakerEmbeddingOffline.mockRejectedValue(
      Object.assign(new Error('boom'), {
        code: 'SPEAKER_EMBEDDING_COMPUTE_FAILED',
      })
    );
    await expect(
      e.extractFromOfflineAudio('off_a', undefined, {
        signal: controller.signal,
      })
    ).rejects.toMatchObject({ code: 'SPEAKER_EMBEDDING_COMPUTE_FAILED' });
  });

  it('without a signal the native call passes every parameter (no operation id)', async () => {
    const e = await engine();
    native.computeSpeakerEmbeddingOffline.mockResolvedValue({
      embedding: [1, 2],
    });
    await e.extractFromOfflineAudio('off_a');
    expect(native.computeSpeakerEmbeddingOffline).toHaveBeenCalledWith(
      e.instanceId,
      'off_a',
      null,
      null,
      null
    );
  });
});
