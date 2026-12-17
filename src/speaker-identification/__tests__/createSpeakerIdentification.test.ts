jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    initializeSpeakerEmbeddingExtractor: jest.fn(),
    destroySpeakerEmbeddingExtractor: jest.fn(),
    computeSpeakerEmbeddingOffline: jest.fn(),
    identifySpeakerOffline: jest.fn(),
    labelSpeakerIdentificationOfflineSegments: jest.fn(),
    verifySpeakerOffline: jest.fn(),
    enrollSpeakerOffline: jest.fn(),
    createSpeakerEmbeddingManager: jest.fn(),
    destroySpeakerEmbeddingManager: jest.fn(),
    speakerEmbeddingManagerAdd: jest.fn(),
    speakerEmbeddingManagerRemove: jest.fn(),
    speakerEmbeddingManagerSearch: jest.fn(),
    speakerEmbeddingManagerVerify: jest.fn(),
    speakerEmbeddingManagerContains: jest.fn(),
    speakerEmbeddingManagerNumSpeakers: jest.fn(),
    speakerEmbeddingManagerAllSpeakerNames: jest.fn(),
    speakerEmbeddingManagerGetEmbedding: jest.fn(),
  },
}));

jest.mock('../../detect/resolveModelInput', () =>
  require('../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn(async () => '/models/speaker-embedding'),
    }
  )
);

jest.mock('../../audiobuffer', () => ({
  createOfflineAudioBufferFromSamples: jest.fn((samples: Float32Array) => ({
    bufferId: `off_temp_${samples.length}`,
  })),
  getOfflineAudioBufferSamplesSlice: jest.fn(
    () => new Float32Array([0.1, 0.2, 0.3, 0.4])
  ),
  getPipelineAudioBufferInfo: jest.fn(async () => ({
    sampleRate: 16000,
    channelCount: 1,
  })),
  releasePipelineAudioBuffer: jest.fn(async () => undefined),
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

jest.mock('../../audiobuffer/offlineRunId', () => ({
  resolveOfflineRunAudioBufferId: jest.fn((value: unknown) => String(value)),
}));

jest.mock('../../segmentbuffer', () => ({
  getOfflineSegmentBufferSegments: jest.fn(),
  createEmptyLiveSegmentBuffer: jest.fn(),
  appendLiveSegment: jest.fn(),
  finalizeLiveSegmentBuffer: jest.fn(),
  releasePipelineSegmentBuffer: jest.fn(),
}));

jest.mock('../../segmentbuffer/populateOfflineSegmentBuffer', () => ({
  ...jest.requireActual('../../segmentbuffer/populateOfflineSegmentBuffer'),
  populateOfflineSegmentBufferIfEmpty: jest.fn(),
}));

jest.mock('../../segmentbuffer/ids', () => ({
  ...jest.requireActual('../../segmentbuffer/ids'),
  resolveOfflineSegmentBufferId: jest.fn((value: unknown) => String(value)),
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import * as audiobuffer from '../../audiobuffer';
import * as segmentbuffer from '../../segmentbuffer';
import { populateOfflineSegmentBufferIfEmpty } from '../../segmentbuffer/populateOfflineSegmentBuffer';
import { createSpeakerIdentification } from '../index';

describe('createSpeakerIdentification', () => {
  const native = SherpaOnnx as unknown as {
    initializeSpeakerEmbeddingExtractor: jest.Mock;
    destroySpeakerEmbeddingExtractor: jest.Mock;
    computeSpeakerEmbeddingOffline: jest.Mock;
    identifySpeakerOffline: jest.Mock;
    labelSpeakerIdentificationOfflineSegments: jest.Mock;
    verifySpeakerOffline: jest.Mock;
    enrollSpeakerOffline: jest.Mock;
    createSpeakerEmbeddingManager: jest.Mock;
    destroySpeakerEmbeddingManager: jest.Mock;
    speakerEmbeddingManagerAdd: jest.Mock;
    speakerEmbeddingManagerRemove: jest.Mock;
    speakerEmbeddingManagerSearch: jest.Mock;
    speakerEmbeddingManagerVerify: jest.Mock;
    speakerEmbeddingManagerContains: jest.Mock;
    speakerEmbeddingManagerNumSpeakers: jest.Mock;
    speakerEmbeddingManagerAllSpeakerNames: jest.Mock;
    speakerEmbeddingManagerGetEmbedding: jest.Mock;
  };

  const segs = segmentbuffer as unknown as {
    getOfflineSegmentBufferSegments: jest.Mock;
    createEmptyLiveSegmentBuffer: jest.Mock;
    appendLiveSegment: jest.Mock;
    finalizeLiveSegmentBuffer: jest.Mock;
    releasePipelineSegmentBuffer: jest.Mock;
    resolveOfflineSegmentBufferId: jest.Mock;
  };

  const emb = [1, 2, 3, 4];
  const AUDIO_ID = 'off_123e4567-e89b-12d3-a456-426614174000';
  const SEGS_IN = 'seg_off_123e4567-e89b-12d3-a456-426614174000';
  const SEGS_OUT = 'seg_off_223e4567-e89b-12d3-a456-426614174000';
  const STAGING_LIVE = 'seg_live_323e4567-e89b-12d3-a456-426614174000';

  beforeEach(() => {
    jest.clearAllMocks();
    native.initializeSpeakerEmbeddingExtractor.mockResolvedValue({
      success: true,
      dim: 4,
      modelType: 'wespeaker',
    });
    native.destroySpeakerEmbeddingExtractor.mockResolvedValue(null);
    native.computeSpeakerEmbeddingOffline.mockResolvedValue({ embedding: emb });
    native.identifySpeakerOffline.mockResolvedValue({ name: 'alice' });
    native.labelSpeakerIdentificationOfflineSegments.mockResolvedValue({
      labeledCount: 1,
      unknownCount: 1,
    });
    native.verifySpeakerOffline.mockResolvedValue({ ok: true });
    native.enrollSpeakerOffline.mockImplementation(
      async (
        _instanceId: string,
        _managerId: string,
        _name: string,
        audioBufferIds: string[]
      ) => ({
        ok: true,
        embeddings: Array.from(
          { length: Math.max(1, audioBufferIds.length) },
          () => emb
        ).flat(),
      })
    );
    native.createSpeakerEmbeddingManager.mockResolvedValue({ success: true });
    native.destroySpeakerEmbeddingManager.mockResolvedValue(null);
    native.speakerEmbeddingManagerAdd.mockResolvedValue({ ok: true });
    native.speakerEmbeddingManagerRemove.mockResolvedValue({ ok: true });
    native.speakerEmbeddingManagerSearch.mockResolvedValue({ name: 'alice' });
    native.speakerEmbeddingManagerVerify.mockResolvedValue({ ok: true });
    native.speakerEmbeddingManagerContains.mockResolvedValue({ ok: false });
    native.speakerEmbeddingManagerNumSpeakers.mockResolvedValue(1);
    native.speakerEmbeddingManagerAllSpeakerNames.mockResolvedValue({
      names: ['alice'],
    });
    native.speakerEmbeddingManagerGetEmbedding.mockResolvedValue({
      embedding: emb,
    });

    segs.createEmptyLiveSegmentBuffer.mockResolvedValue({
      bufferId: STAGING_LIVE,
      info: { bufferId: STAGING_LIVE },
    });
    segs.appendLiveSegment.mockResolvedValue({
      segmentId: 's1',
      segmentIndex: 0,
    });
    segs.finalizeLiveSegmentBuffer.mockResolvedValue(undefined);
    (populateOfflineSegmentBufferIfEmpty as jest.Mock).mockResolvedValue(
      undefined
    );
    segs.releasePipelineSegmentBuffer.mockResolvedValue(undefined);
  });

  it('enroll → identify → verify → destroy round-trip', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    expect(sid.instanceId).toMatch(/^speakerEmbedding_/);
    expect(sid.managerId).toMatch(/^speakerEmbeddingManager_/);
    expect(sid.dim).toBe(4);
    expect(native.initializeSpeakerEmbeddingExtractor).toHaveBeenCalledWith(
      sid.instanceId,
      expect.objectContaining({
        initMode: 'auto',
        modelDir: '/models/speaker-embedding',
      })
    );
    expect(native.createSpeakerEmbeddingManager).toHaveBeenCalledWith(
      sid.managerId,
      4
    );

    await sid.enroll('alice', ['off_a', 'off_b']);
    expect(native.enrollSpeakerOffline).toHaveBeenCalledTimes(1);
    expect(native.enrollSpeakerOffline).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      'alice',
      ['off_a', 'off_b'],
      null,
      null
    );
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerAdd).not.toHaveBeenCalled();

    const identified = await sid.identify('off_query', { threshold: 0.6 });
    expect(identified).toEqual({ name: 'alice' });
    expect(native.identifySpeakerOffline).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      'off_query',
      0.6,
      null,
      null,
      null
    );
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerSearch).not.toHaveBeenCalled();

    await expect(sid.verify('alice', 'off_query')).resolves.toBe(true);
    expect(native.verifySpeakerOffline).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      'off_query',
      'alice',
      0.5,
      null,
      null
    );
    expect(native.speakerEmbeddingManagerVerify).not.toHaveBeenCalled();
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();

    await expect(sid.listSpeakers()).resolves.toEqual(['alice']);
    native.speakerEmbeddingManagerContains.mockResolvedValue({ ok: true });
    await expect(sid.contains('alice')).resolves.toBe(true);
    await expect(sid.numSpeakers()).resolves.toBe(1);

    await sid.destroy();
    expect(native.destroySpeakerEmbeddingManager).toHaveBeenCalledWith(
      sid.managerId
    );
    expect(native.destroySpeakerEmbeddingExtractor).toHaveBeenCalledWith(
      sid.instanceId
    );
  });

  it('guards methods after destroy', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await sid.destroy();
    await expect(sid.listSpeakers()).rejects.toThrow(/has been destroyed/);
  });

  it('returns null name when search misses', async () => {
    native.identifySpeakerOffline.mockResolvedValue({ name: '' });
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(sid.identify('off_query')).resolves.toEqual({ name: null });
    expect(native.identifySpeakerOffline).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      'off_query',
      0.5,
      null,
      null,
      null
    );
    expect(native.speakerEmbeddingManagerSearch).not.toHaveBeenCalled();
  });

  it('search matches a precomputed embedding against the gallery', async () => {
    const emb = new Float32Array([0.1, 0.2, 0.3, 0.4]);
    native.speakerEmbeddingManagerSearch.mockResolvedValue({ name: 'alice' });
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(sid.search(emb, { threshold: 0.55 })).resolves.toBe('alice');
    expect(native.speakerEmbeddingManagerSearch).toHaveBeenCalledTimes(1);
    expect(native.speakerEmbeddingManagerSearch.mock.calls[0]![0]).toBe(
      sid.managerId
    );
    expect(native.speakerEmbeddingManagerSearch.mock.calls[0]![1]).toEqual(
      Array.from(emb)
    );
    expect(native.speakerEmbeddingManagerSearch.mock.calls[0]![2]).toBe(0.55);

    native.speakerEmbeddingManagerSearch.mockResolvedValue({ name: '  ' });
    await expect(sid.search(emb)).resolves.toBeNull();
    expect(native.speakerEmbeddingManagerSearch.mock.calls.at(-1)![2]).toBe(
      0.5
    );

    await expect(sid.search(new Float32Array([1, 2]))).rejects.toThrow(
      /does not match manager dim/
    );
    await expect(sid.search(new Float32Array(0))).rejects.toThrow(
      /non-empty Float32Array/
    );
  });

  it('enroll rejects duplicate name before extracting embeddings', async () => {
    native.speakerEmbeddingManagerContains.mockResolvedValue({ ok: true });
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(sid.enroll('alice', 'off_a')).rejects.toThrow(
      /already enrolled/
    );
    expect(native.enrollSpeakerOffline).not.toHaveBeenCalled();
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerAdd).not.toHaveBeenCalled();
  });

  it('enrollOfflineSegments rejects duplicate name before extracting spans', async () => {
    native.speakerEmbeddingManagerContains.mockResolvedValue({ ok: true });
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
      },
    ]);
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(
      sid.enrollOfflineSegments('alice', AUDIO_ID, SEGS_IN)
    ).rejects.toThrow(/already enrolled/);
    expect(native.enrollSpeakerOffline).not.toHaveBeenCalled();
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerAdd).not.toHaveBeenCalled();
  });

  it('enrollOfflineSegments enrolls speech spans via enrollSpeakerOffline', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'b',
        kind: 'alignment',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 1600,
        endSample: 3200,
        sampleRate: 16000,
        durationUs: 100_000,
        payload: {
          text: 'x',
          timingMode: 'proportional',
          granularity: 'word',
        },
      },
      {
        id: 'c',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 3200,
        endSample: 4800,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'empty',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 5000,
        endSample: 5000,
        sampleRate: 16000,
        durationUs: 0,
      },
    ]);

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await sid.enrollOfflineSegments('alice', AUDIO_ID, SEGS_IN);

    expect(segs.getOfflineSegmentBufferSegments).toHaveBeenCalledWith(SEGS_IN);
    expect(native.enrollSpeakerOffline).toHaveBeenCalledTimes(1);
    expect(native.enrollSpeakerOffline).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      'alice',
      [AUDIO_ID, AUDIO_ID],
      [0, 3200],
      [1600, 4800]
    );
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerAdd).not.toHaveBeenCalled();
    expect(
      audiobuffer.getOfflineAudioBufferSamplesSlice
    ).not.toHaveBeenCalled();
    expect(
      audiobuffer.createOfflineAudioBufferFromSamples
    ).not.toHaveBeenCalled();
  });

  it('enrollOfflineSegments rejects when no speech spans', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'alignment',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 100,
        sampleRate: 16000,
        durationUs: 10_000,
        payload: {
          text: 'x',
          timingMode: 'proportional',
          granularity: 'word',
        },
      },
    ]);

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.enrollOfflineSegments('alice', AUDIO_ID, SEGS_IN)
    ).rejects.toThrow(/at least one non-empty speech span/);
  });

  it('enrollOfflineSegments name list enrolls one speaker per span', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'c',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 3200,
        endSample: 4800,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await sid.enrollOfflineSegments(['alice', 'bob'], AUDIO_ID, SEGS_IN);

    expect(native.enrollSpeakerOffline).toHaveBeenCalledTimes(2);
    expect(native.enrollSpeakerOffline).toHaveBeenNthCalledWith(
      1,
      sid.instanceId,
      sid.managerId,
      'alice',
      [AUDIO_ID],
      [0],
      [1600]
    );
    expect(native.enrollSpeakerOffline).toHaveBeenNthCalledWith(
      2,
      sid.instanceId,
      sid.managerId,
      'bob',
      [AUDIO_ID],
      [3200],
      [4800]
    );
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerAdd).not.toHaveBeenCalled();
  });

  it('enrollOfflineSegments name list groups duplicate names into one add', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'b',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 2000,
        endSample: 3600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'c',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 4000,
        endSample: 5600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await sid.enrollOfflineSegments(
      ['alice', 'bob', 'alice'],
      AUDIO_ID,
      SEGS_IN
    );

    expect(native.enrollSpeakerOffline).toHaveBeenCalledTimes(2);
    expect(native.enrollSpeakerOffline).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      'alice',
      [AUDIO_ID, AUDIO_ID],
      [0, 4000],
      [1600, 5600]
    );
    expect(native.enrollSpeakerOffline).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      'bob',
      [AUDIO_ID],
      [2000],
      [3600]
    );
    expect(native.speakerEmbeddingManagerAdd).not.toHaveBeenCalled();
  });

  it('enrollOfflineSegments rejects name list length mismatch before extract', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'c',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 3200,
        endSample: 4800,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.enrollOfflineSegments(['alice'], AUDIO_ID, SEGS_IN)
    ).rejects.toThrow(
      /name list length \(1\) must match speech span count \(2\)/
    );
    expect(native.enrollSpeakerOffline).not.toHaveBeenCalled();
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerAdd).not.toHaveBeenCalled();
  });

  it('enrollOfflineSegments rejects empty name in list before extract', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.enrollOfflineSegments(['  '], AUDIO_ID, SEGS_IN)
    ).rejects.toThrow(/names\[0\] must be a non-empty string/);
    expect(native.enrollSpeakerOffline).not.toHaveBeenCalled();
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
  });

  it('enrollOfflineSegments rejects already-enrolled name in list before extract', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'c',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 3200,
        endSample: 4800,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);
    native.speakerEmbeddingManagerContains.mockImplementation(
      async (_id: string, name: string) => ({ ok: name === 'bob' })
    );

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.enrollOfflineSegments(['alice', 'bob'], AUDIO_ID, SEGS_IN)
    ).rejects.toThrow(/Speaker 'bob' is already enrolled/);
    expect(native.enrollSpeakerOffline).not.toHaveBeenCalled();
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerAdd).not.toHaveBeenCalled();
  });

  it('labelOfflineSegments stages sid payloads and populates out', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
        confidence: 0.9,
      },
      {
        id: 'b',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 2000,
        endSample: 3600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);
    native.identifySpeakerOffline
      .mockResolvedValueOnce({ name: 'alice' })
      .mockResolvedValueOnce({ name: '' });

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    const result = await sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
      threshold: 0.55,
      onLabeled: jest.fn(),
    });

    expect(result).toEqual({ labeledCount: 1, unknownCount: 1 });
    expect(native.identifySpeakerOffline).toHaveBeenNthCalledWith(
      1,
      sid.instanceId,
      sid.managerId,
      AUDIO_ID,
      0.55,
      0,
      1600,
      null
    );
    expect(native.identifySpeakerOffline).toHaveBeenNthCalledWith(
      2,
      sid.instanceId,
      sid.managerId,
      AUDIO_ID,
      0.55,
      2000,
      3600,
      null
    );
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerSearch).not.toHaveBeenCalled();
    expect(
      audiobuffer.getOfflineAudioBufferSamplesSlice
    ).not.toHaveBeenCalled();
    expect(segs.createEmptyLiveSegmentBuffer).toHaveBeenCalledWith({
      sourceAudioBufferId: AUDIO_ID,
      spooling: { mode: 'on' },
    });
    expect(segs.appendLiveSegment).toHaveBeenCalledTimes(2);
    expect(segs.appendLiveSegment).toHaveBeenNthCalledWith(
      1,
      STAGING_LIVE,
      expect.objectContaining({
        kind: 'speech',
        startSample: 0,
        endSample: 1600,
        payload: { source: 'sid', speakerName: 'alice' },
      })
    );
    expect(segs.appendLiveSegment).toHaveBeenNthCalledWith(
      2,
      STAGING_LIVE,
      expect.objectContaining({
        payload: { source: 'sid', speakerName: null },
      })
    );
    expect(segs.finalizeLiveSegmentBuffer).toHaveBeenCalledWith(STAGING_LIVE);
    expect(
      populateOfflineSegmentBufferIfEmpty as jest.Mock
    ).toHaveBeenCalledWith(SEGS_OUT, STAGING_LIVE);
    expect(segs.releasePipelineSegmentBuffer).toHaveBeenCalledWith(
      STAGING_LIVE
    );
  });

  it('labelOfflineSegments invokes native labelSpeakerIdentificationOfflineSegments on fast-path when no callbacks are passed', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    const result = await sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
      threshold: 0.55,
    });

    expect(result).toEqual({ labeledCount: 1, unknownCount: 1 });
    expect(
      native.labelSpeakerIdentificationOfflineSegments
    ).toHaveBeenCalledWith(
      sid.instanceId,
      sid.managerId,
      AUDIO_ID,
      SEGS_IN,
      SEGS_OUT,
      0.55
    );
    expect(native.identifySpeakerOffline).not.toHaveBeenCalled();
    expect(segs.createEmptyLiveSegmentBuffer).not.toHaveBeenCalled();
  });

  it('labelOfflineSegments releases staging on failure', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);
    segs.appendLiveSegment.mockRejectedValue(new Error('append failed'));

    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
        onLabeled: jest.fn(),
      })
    ).rejects.toThrow(/append failed/);
    expect(segs.releasePipelineSegmentBuffer).toHaveBeenCalledWith(
      STAGING_LIVE
    );
  });

  it('labelOfflineSegments emits onProgress before each span extract', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'b',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 2000,
        endSample: 3600,
        sampleRate: 16000,
        durationUs: 200_000,
      },
    ]);

    const onProgress = jest.fn();
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
      onProgress,
    });

    expect(onProgress).toHaveBeenCalledTimes(2);
    expect(onProgress).toHaveBeenNthCalledWith(
      1,
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 2,
        fraction: 0,
        currentSegmentDurationUs: 100_000,
      })
    );
    expect(onProgress).toHaveBeenNthCalledWith(
      2,
      expect.objectContaining({
        currentSegment: 1,
        totalSegments: 2,
        fraction: 0.5,
        currentSegmentDurationUs: 200_000,
      })
    );
    const firstElapsed = onProgress.mock.calls[0]![0].elapsedMs as number;
    const secondElapsed = onProgress.mock.calls[1]![0].elapsedMs as number;
    expect(secondElapsed).toBeGreaterThanOrEqual(firstElapsed);

    const firstProgressOrder = onProgress.mock.invocationCallOrder[0]!;
    const firstIdentifyOrder =
      native.identifySpeakerOffline.mock.invocationCallOrder[0]!;
    expect(firstProgressOrder).toBeLessThan(firstIdentifyOrder);
    expect(
      audiobuffer.getOfflineAudioBufferSamplesSlice
    ).not.toHaveBeenCalled();
  });

  it('labelOfflineSegments rejects non-function onProgress', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([]);
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(
      sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
        onProgress: 123 as any,
      })
    ).rejects.toThrow(/onProgress must be a function/);
  });

  it('labelOfflineSegments ignores an onProgress that throws and still labels', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);
    const onProgress = jest.fn(() => {
      throw new Error('progress failed');
    });
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, { onProgress });
    expect(onProgress).toHaveBeenCalled();
    expect(
      native.identifySpeakerOffline.mock.calls.length +
        native.computeSpeakerEmbeddingOffline.mock.calls.length
    ).toBeGreaterThan(0);
  });

  it('labelOfflineSegments with zero speech spans skips onProgress', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'alignment',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 100,
        sampleRate: 16000,
        durationUs: 10_000,
        payload: {
          text: 'x',
          timingMode: 'proportional',
          granularity: 'word',
        },
      },
    ]);
    const onProgress = jest.fn();
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, { onProgress })
    ).resolves.toEqual({ labeledCount: 0, unknownCount: 0 });
    expect(onProgress).not.toHaveBeenCalled();
    expect(segs.createEmptyLiveSegmentBuffer).not.toHaveBeenCalled();
  });

  it('enrollOfflineSegments emits onProgress per speech span', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'c',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 3200,
        endSample: 4800,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);
    const onProgress = jest.fn();
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await sid.enrollOfflineSegments('alice', AUDIO_ID, SEGS_IN, { onProgress });

    expect(onProgress).toHaveBeenCalledTimes(2);
    expect(onProgress).toHaveBeenNthCalledWith(
      1,
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 2,
        fraction: 0,
      })
    );
    expect(onProgress).toHaveBeenNthCalledWith(
      2,
      expect.objectContaining({
        currentSegment: 1,
        totalSegments: 2,
        fraction: 0.5,
      })
    );
  });

  it('verifyOfflineSegments checks each speech span against one name', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'b',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 2000,
        endSample: 3600,
        sampleRate: 16000,
        durationUs: 200_000,
      },
    ]);
    native.verifySpeakerOffline
      .mockResolvedValueOnce({ ok: true })
      .mockResolvedValueOnce({ ok: false });

    const onProgress = jest.fn();
    const onVerified = jest.fn();
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.verifyOfflineSegments('alice', AUDIO_ID, SEGS_IN, {
        threshold: 0.55,
        onProgress,
        onVerified,
      })
    ).resolves.toEqual({
      matchCount: 1,
      mismatchCount: 1,
      matches: [true, false],
    });

    expect(native.verifySpeakerOffline).toHaveBeenNthCalledWith(
      1,
      sid.instanceId,
      sid.managerId,
      AUDIO_ID,
      'alice',
      0.55,
      0,
      1600
    );
    expect(native.verifySpeakerOffline).toHaveBeenNthCalledWith(
      2,
      sid.instanceId,
      sid.managerId,
      AUDIO_ID,
      'alice',
      0.55,
      2000,
      3600
    );
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.speakerEmbeddingManagerVerify).not.toHaveBeenCalled();
    expect(onProgress).toHaveBeenCalledTimes(2);
    expect(onVerified).toHaveBeenNthCalledWith(
      1,
      expect.objectContaining({
        segmentIndex: 0,
        totalSegments: 2,
        expectedName: 'alice',
        matched: true,
        durationUs: 100_000,
      })
    );
    expect(onVerified).toHaveBeenNthCalledWith(
      2,
      expect.objectContaining({
        segmentIndex: 1,
        expectedName: 'alice',
        matched: false,
        durationUs: 200_000,
      })
    );
  });

  it('verifyOfflineSegments name list verifies each span against its name', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'b',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 2000,
        endSample: 3600,
        sampleRate: 16000,
        durationUs: 200_000,
      },
    ]);
    native.verifySpeakerOffline
      .mockResolvedValueOnce({ ok: true })
      .mockResolvedValueOnce({ ok: false });

    const onVerified = jest.fn();
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.verifyOfflineSegments(['alice', 'bob'], AUDIO_ID, SEGS_IN, {
        onVerified,
      })
    ).resolves.toEqual({
      matchCount: 1,
      mismatchCount: 1,
      matches: [true, false],
    });

    expect(native.verifySpeakerOffline).toHaveBeenNthCalledWith(
      1,
      sid.instanceId,
      sid.managerId,
      AUDIO_ID,
      'alice',
      0.5,
      0,
      1600
    );
    expect(native.verifySpeakerOffline).toHaveBeenNthCalledWith(
      2,
      sid.instanceId,
      sid.managerId,
      AUDIO_ID,
      'bob',
      0.5,
      2000,
      3600
    );
    expect(native.speakerEmbeddingManagerVerify).not.toHaveBeenCalled();
    expect(onVerified).toHaveBeenNthCalledWith(
      1,
      expect.objectContaining({ expectedName: 'alice', matched: true })
    );
    expect(onVerified).toHaveBeenNthCalledWith(
      2,
      expect.objectContaining({ expectedName: 'bob', matched: false })
    );
  });

  it('verifyOfflineSegments rejects name list length mismatch before extract', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'b',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 2000,
        endSample: 3600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(
      sid.verifyOfflineSegments(['alice'], AUDIO_ID, SEGS_IN)
    ).rejects.toThrow(
      /name list length \(1\) must match speech span count \(2\)/
    );
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.verifySpeakerOffline).not.toHaveBeenCalled();
  });

  it('verifyOfflineSegments rejects when no speech spans', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'sil',
        kind: 'silence',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
      },
    ]);
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(
      sid.verifyOfflineSegments('alice', AUDIO_ID, SEGS_IN)
    ).rejects.toThrow(/at least one non-empty speech span/);
    expect(native.computeSpeakerEmbeddingOffline).not.toHaveBeenCalled();
    expect(native.verifySpeakerOffline).not.toHaveBeenCalled();
  });

  it('verifyOfflineSegments rejects non-function onVerified', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(
      sid.verifyOfflineSegments('alice', AUDIO_ID, SEGS_IN, {
        onVerified: 123 as any,
      })
    ).rejects.toThrow(/onVerified must be a function/);
  });

  it('labelOfflineSegments emits onLabeled after each append with speakerName', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'b',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 2000,
        endSample: 3600,
        sampleRate: 16000,
        durationUs: 200_000,
      },
    ]);
    native.identifySpeakerOffline
      .mockResolvedValueOnce({ name: 'alice' })
      .mockResolvedValueOnce({ name: '' });

    const onProgress = jest.fn();
    const onLabeled = jest.fn();
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
      onProgress,
      onLabeled,
    });

    expect(onLabeled).toHaveBeenCalledTimes(2);
    expect(onLabeled).toHaveBeenNthCalledWith(1, {
      segmentIndex: 0,
      totalSegments: 2,
      startSample: 0,
      endSample: 1600,
      sampleRate: 16000,
      durationUs: 100_000,
      speakerName: 'alice',
    });
    expect(onLabeled).toHaveBeenNthCalledWith(2, {
      segmentIndex: 1,
      totalSegments: 2,
      startSample: 2000,
      endSample: 3600,
      sampleRate: 16000,
      durationUs: 200_000,
      speakerName: null,
    });

    const progress0 = onProgress.mock.invocationCallOrder[0]!;
    const append0 = segs.appendLiveSegment.mock.invocationCallOrder[0]!;
    const labeled0 = onLabeled.mock.invocationCallOrder[0]!;
    expect(progress0).toBeLessThan(append0);
    expect(append0).toBeLessThan(labeled0);
  });

  it('labelOfflineSegments rejects non-function onLabeled', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(
      sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
        onLabeled: 123 as any,
      })
    ).rejects.toThrow(/onLabeled must be a function/);
  });

  it('labelOfflineSegments aborts when onLabeled throws and releases staging', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ]);
    const onLabeled = jest.fn(() => {
      throw new Error('labeled failed');
    });
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, { onLabeled })
    ).rejects.toThrow(/labeled failed/);
    expect(segs.appendLiveSegment).toHaveBeenCalledTimes(1);
    expect(segs.finalizeLiveSegmentBuffer).not.toHaveBeenCalled();
    expect(segs.releasePipelineSegmentBuffer).toHaveBeenCalledWith(
      STAGING_LIVE
    );
  });

  it('labelOfflineSegments with zero speech spans skips onLabeled', async () => {
    segs.getOfflineSegmentBufferSegments.mockResolvedValue([]);
    const onLabeled = jest.fn();
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await expect(
      sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, { onLabeled })
    ).resolves.toEqual({ labeledCount: 0, unknownCount: 0 });
    expect(onLabeled).not.toHaveBeenCalled();
  });

  it('exportEnrollments reads native GetEmbedding as one averaged row', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });

    await sid.enroll('alice', ['off_a', 'off_b']);
    const bundle = await sid.exportEnrollments();
    expect(bundle).toEqual({
      version: 1,
      dim: 4,
      modelKey: expect.any(String),
      speakers: [
        {
          name: 'alice',
          embeddings: [emb],
        },
      ],
    });
    expect(native.speakerEmbeddingManagerAllSpeakerNames).toHaveBeenCalledWith(
      sid.managerId
    );
    expect(native.speakerEmbeddingManagerGetEmbedding).toHaveBeenCalledWith(
      sid.managerId,
      'alice'
    );

    await sid.destroy();

    const sid2 = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    native.speakerEmbeddingManagerAdd.mockClear();

    await expect(sid2.importEnrollments(bundle)).resolves.toEqual({
      imported: 1,
      skipped: 0,
    });
    expect(native.speakerEmbeddingManagerAdd).toHaveBeenCalledWith(
      sid2.managerId,
      'alice',
      emb,
      1
    );

    const reexported = await sid2.exportEnrollments();
    expect(reexported.speakers).toEqual(bundle.speakers);
    expect(reexported.modelKey).toBe(bundle.modelKey);
  });

  it('importEnrollments accepts multi-clip rows; re-export is one averaged row', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    const incoming = {
      version: 1 as const,
      dim: 4,
      speakers: [{ name: 'alice', embeddings: [emb, emb] }],
    };

    await expect(sid.importEnrollments(incoming)).resolves.toEqual({
      imported: 1,
      skipped: 0,
    });
    expect(native.speakerEmbeddingManagerAdd).toHaveBeenCalledWith(
      sid.managerId,
      'alice',
      [...emb, ...emb],
      2
    );

    const reexported = await sid.exportEnrollments();
    expect(reexported.speakers).toEqual([{ name: 'alice', embeddings: [emb] }]);
  });

  it('exportEnrollments rejects a listed speaker without a native embedding', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    native.speakerEmbeddingManagerGetEmbedding.mockResolvedValue({
      embedding: null,
    });
    await expect(sid.exportEnrollments()).rejects.toThrow(
      /SPEAKER_IDENTIFICATION_ENROLL_INVALID_RESULT/
    );
  });

  it('importEnrollments rejects name collision unless replaceExisting', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await sid.enroll('alice', 'off_a');
    const bundle = await sid.exportEnrollments();

    native.speakerEmbeddingManagerAdd.mockResolvedValueOnce({ ok: false });
    await expect(sid.importEnrollments(bundle)).rejects.toThrow(
      /name may already exist/
    );

    native.speakerEmbeddingManagerAdd.mockResolvedValue({ ok: true });
    native.speakerEmbeddingManagerRemove.mockResolvedValue({ ok: true });
    await expect(
      sid.importEnrollments(bundle, { replaceExisting: true })
    ).resolves.toEqual({ imported: 1, skipped: 0 });
    expect(native.speakerEmbeddingManagerRemove).toHaveBeenCalledWith(
      sid.managerId,
      'alice'
    );
    expect(native.speakerEmbeddingManagerAdd).toHaveBeenCalled();
  });

  it('importEnrollments rejects dim mismatch', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(
      sid.importEnrollments({
        version: 1,
        dim: 8,
        speakers: [{ name: 'alice', embeddings: [[1, 2, 3, 4, 5, 6, 7, 8]] }],
      })
    ).rejects.toThrow(/SPEAKER_IDENTIFICATION_ENROLLMENT_DIM_MISMATCH/);
  });

  it('importEnrollments rejects modelKey mismatch', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await expect(
      sid.importEnrollments({
        version: 1,
        dim: 4,
        modelKey: JSON.stringify({
          modelKey: '/other-model',
          provider: 'cpu',
          numThreads: 1,
        }),
        speakers: [{ name: 'alice', embeddings: [emb] }],
      })
    ).rejects.toThrow(/SPEAKER_IDENTIFICATION_ENROLLMENT_MODEL_MISMATCH/);
  });

  it('importEnrollments accepts same weights path with different numThreads', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
      numThreads: 2,
    });
    await expect(
      sid.importEnrollments({
        version: 1,
        dim: 4,
        modelKey: JSON.stringify({
          modelKey: '/models/speaker-embedding',
          provider: 'cpu',
          numThreads: 1,
        }),
        speakers: [{ name: 'alice', embeddings: [emb] }],
      })
    ).resolves.toEqual({ imported: 1, skipped: 0 });
  });

  it('removeSpeaker drops the speaker from native export', async () => {
    const sid = await createSpeakerIdentification({
      modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
    });
    await sid.enroll('alice', 'off_a');
    await expect(sid.exportEnrollments()).resolves.toEqual(
      expect.objectContaining({
        speakers: [expect.objectContaining({ name: 'alice' })],
      })
    );

    await expect(sid.removeSpeaker('alice')).resolves.toBe(true);
    native.speakerEmbeddingManagerAllSpeakerNames.mockResolvedValue({
      names: [],
    });
    await expect(sid.exportEnrollments()).resolves.toEqual(
      expect.objectContaining({ speakers: [] })
    );
  });

  describe('signal', () => {
    const cancelled = { name: 'AbortError', code: 'ORCHESTRATION_CANCELLED' };
    const twoSpans = [
      {
        id: 'a',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 0,
        endSample: 1600,
        sampleRate: 16000,
        durationUs: 100_000,
      },
      {
        id: 'b',
        kind: 'speech',
        sourceAudioBufferId: AUDIO_ID,
        startSample: 3200,
        endSample: 4800,
        sampleRate: 16000,
        durationUs: 100_000,
      },
    ];

    function abortedSignal(): AbortSignal {
      const controller = new AbortController();
      controller.abort();
      return controller.signal;
    }

    async function makeSid() {
      return createSpeakerIdentification({
        modelSource: { kind: 'fs', path: '/models/speaker-embedding' },
      });
    }

    beforeEach(() => {
      segs.getOfflineSegmentBufferSegments.mockResolvedValue(twoSpans);
    });

    it('enrollOfflineSegments rejects before reading spans when already aborted', async () => {
      const sid = await makeSid();
      await expect(
        sid.enrollOfflineSegments(['alice', 'bob'], AUDIO_ID, SEGS_IN, {
          signal: abortedSignal(),
        })
      ).rejects.toMatchObject(cancelled);
      expect(segs.getOfflineSegmentBufferSegments).not.toHaveBeenCalled();
      expect(native.enrollSpeakerOffline).not.toHaveBeenCalled();
    });

    it('enrollOfflineSegments stops between speakers and removes the ones it enrolled', async () => {
      const sid = await makeSid();
      const controller = new AbortController();
      native.enrollSpeakerOffline.mockImplementationOnce(async () => {
        controller.abort();
        return { ok: true, embeddings: emb };
      });

      await expect(
        sid.enrollOfflineSegments(['alice', 'bob'], AUDIO_ID, SEGS_IN, {
          signal: controller.signal,
        })
      ).rejects.toMatchObject(cancelled);

      expect(native.enrollSpeakerOffline).toHaveBeenCalledTimes(1);
      expect(native.speakerEmbeddingManagerRemove).toHaveBeenCalledTimes(1);
      expect(native.speakerEmbeddingManagerRemove).toHaveBeenCalledWith(
        sid.managerId,
        'alice'
      );
    });

    it('enrollOfflineSegments reports no progress after the abort', async () => {
      const sid = await makeSid();
      const controller = new AbortController();
      const onProgress = jest.fn(() => controller.abort());

      await expect(
        sid.enrollOfflineSegments(['alice', 'bob'], AUDIO_ID, SEGS_IN, {
          onProgress,
          signal: controller.signal,
        })
      ).rejects.toMatchObject(cancelled);

      expect(onProgress).toHaveBeenCalledTimes(1);
      expect(native.enrollSpeakerOffline).not.toHaveBeenCalled();
      expect(native.speakerEmbeddingManagerRemove).not.toHaveBeenCalled();
    });

    it('labelOfflineSegments rejects before the native call when already aborted', async () => {
      const sid = await makeSid();
      await expect(
        sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
          signal: abortedSignal(),
        })
      ).rejects.toMatchObject(cancelled);
      expect(
        native.labelSpeakerIdentificationOfflineSegments
      ).not.toHaveBeenCalled();
      expect(native.identifySpeakerOffline).not.toHaveBeenCalled();
      expect(segs.createEmptyLiveSegmentBuffer).not.toHaveBeenCalled();
    });

    it('labelOfflineSegments runs span by span when a signal is passed', async () => {
      const sid = await makeSid();
      const result = await sid.labelOfflineSegments(
        AUDIO_ID,
        SEGS_IN,
        SEGS_OUT,
        { signal: new AbortController().signal }
      );
      expect(
        native.labelSpeakerIdentificationOfflineSegments
      ).not.toHaveBeenCalled();
      expect(native.identifySpeakerOffline).toHaveBeenCalledTimes(2);
      expect(result).toEqual({ labeledCount: 2, unknownCount: 0 });
    });

    it('labelOfflineSegments stops between spans, releases staging and leaves segmentsOut empty', async () => {
      const sid = await makeSid();
      const controller = new AbortController();
      const onProgress = jest.fn();
      const onLabeled = jest.fn(() => controller.abort());

      await expect(
        sid.labelOfflineSegments(AUDIO_ID, SEGS_IN, SEGS_OUT, {
          onProgress,
          onLabeled,
          signal: controller.signal,
        })
      ).rejects.toMatchObject(cancelled);

      expect(native.identifySpeakerOffline).toHaveBeenCalledTimes(1);
      expect(onProgress).toHaveBeenCalledTimes(1);
      expect(onLabeled).toHaveBeenCalledTimes(1);
      expect(segs.finalizeLiveSegmentBuffer).not.toHaveBeenCalled();
      expect(
        populateOfflineSegmentBufferIfEmpty as jest.Mock
      ).not.toHaveBeenCalled();
      expect(segs.releasePipelineSegmentBuffer).toHaveBeenCalledWith(
        STAGING_LIVE
      );
    });

    it('verifyOfflineSegments rejects before reading spans when already aborted', async () => {
      const sid = await makeSid();
      await expect(
        sid.verifyOfflineSegments('alice', AUDIO_ID, SEGS_IN, {
          signal: abortedSignal(),
        })
      ).rejects.toMatchObject(cancelled);
      expect(segs.getOfflineSegmentBufferSegments).not.toHaveBeenCalled();
      expect(native.verifySpeakerOffline).not.toHaveBeenCalled();
    });

    it('verifyOfflineSegments stops between spans with no callback after the abort', async () => {
      const sid = await makeSid();
      const controller = new AbortController();
      const onProgress = jest.fn();
      const onVerified = jest.fn(() => controller.abort());

      await expect(
        sid.verifyOfflineSegments('alice', AUDIO_ID, SEGS_IN, {
          onProgress,
          onVerified,
          signal: controller.signal,
        })
      ).rejects.toMatchObject(cancelled);

      expect(native.verifySpeakerOffline).toHaveBeenCalledTimes(1);
      expect(onProgress).toHaveBeenCalledTimes(1);
      expect(onVerified).toHaveBeenCalledTimes(1);
    });
  });
});
