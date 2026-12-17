jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeSpeakerEmbeddingExtractor: jest.fn(),
    destroySpeakerEmbeddingExtractor: jest.fn(),
    identifySpeakerOffline: jest.fn(),
    cancelSpeakerEmbedding: jest.fn(),
    createSpeakerEmbeddingManager: jest.fn(),
    destroySpeakerEmbeddingManager: jest.fn(),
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

jest.mock('../../audiobuffer/offlineRunId', () => ({
  resolveOfflineRunAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { createSpeakerIdentification } from '../index';

describe('identify cancel', () => {
  const native = SherpaOnnx as unknown as {
    initializeSpeakerEmbeddingExtractor: jest.Mock;
    destroySpeakerEmbeddingExtractor: jest.Mock;
    identifySpeakerOffline: jest.Mock;
    cancelSpeakerEmbedding: jest.Mock;
    createSpeakerEmbeddingManager: jest.Mock;
    destroySpeakerEmbeddingManager: jest.Mock;
  };

  beforeEach(() => {
    jest.clearAllMocks();
    native.initializeSpeakerEmbeddingExtractor.mockResolvedValue({
      success: true,
      dim: 4,
      modelType: 'wespeaker',
    });
    native.destroySpeakerEmbeddingExtractor.mockResolvedValue(null);
    native.createSpeakerEmbeddingManager.mockResolvedValue({ success: true });
    native.destroySpeakerEmbeddingManager.mockResolvedValue(null);
    native.cancelSpeakerEmbedding.mockResolvedValue(undefined);
  });

  async function engine() {
    return createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
  }

  it('an aborted signal cancels the native call and rejects with AbortError', async () => {
    const sid = await engine();
    const controller = new AbortController();
    let rejectNative: (err: unknown) => void = () => {};
    native.identifySpeakerOffline.mockImplementation(
      () =>
        new Promise((_resolve, reject) => {
          rejectNative = reject;
        })
    );
    const pending = sid.identify('off_a', { signal: controller.signal });
    const operationId = native.identifySpeakerOffline.mock.calls[0]![6];
    expect(typeof operationId).toBe('string');

    controller.abort();
    expect(native.cancelSpeakerEmbedding).toHaveBeenCalledWith(operationId);
    rejectNative(
      Object.assign(new Error('x'), { code: 'SPEAKER_EMBEDDING_CANCELLED' })
    );
    await expect(pending).rejects.toMatchObject({
      name: 'AbortError',
      code: 'SPEAKER_EMBEDDING_CANCELLED',
    });
  });

  it('an already aborted signal never reaches native code', async () => {
    const sid = await engine();
    const controller = new AbortController();
    controller.abort();
    await expect(
      sid.identify('off_a', { signal: controller.signal })
    ).rejects.toMatchObject({ name: 'AbortError' });
    expect(native.identifySpeakerOffline).not.toHaveBeenCalled();
  });

  it('without a signal the call passes every parameter (no operation id)', async () => {
    const sid = await engine();
    native.identifySpeakerOffline.mockResolvedValue({ name: 'alice' });
    await expect(sid.identify('off_a', { threshold: 0.6 })).resolves.toEqual({
      name: 'alice',
    });
    expect(native.identifySpeakerOffline).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      'off_a',
      0.6,
      null,
      null,
      null
    );
  });
});
