jest.mock('../../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment.onnx' },
    }),
    alignAccurateForcedCtcFromPcm: jest
      .fn()
      .mockResolvedValueOnce({
        tokens: [
          { text: 'alpha', startMs: 0, endMs: 80 },
          { text: 'beta', startMs: 100, endMs: 180 },
        ],
        consumedTokenCount: 2,
        diagnostics: { ctcBlankRatio: 0.1, framesProcessed: 3200 },
      })
      .mockResolvedValueOnce({
        tokens: [
          { text: 'gamma', startMs: 0, endMs: 70 },
          { text: 'delta', startMs: 90, endMs: 150 },
          { text: 'epsilon', startMs: 160, endMs: 220 },
        ],
        consumedTokenCount: 3,
        diagnostics: { ctcBlankRatio: 0.05, framesProcessed: 3200 },
      }),
  },
}));

jest.mock('../../../utils', () => ({
  resolveBundledAssetPath: jest
    .fn()
    .mockResolvedValue('/resolved/alignment-bundle'),
}));

jest.mock('../../../detect', () =>
  require('../../../../test/jest/resolveFileSourceMock').createResolveFileSourceMock(
    {
      dir: jest.fn().mockResolvedValue('/resolved/alignment-bundle'),
    }
  )
);

jest.mock('../../../audiobuffer', () => ({
  getPipelineAudioBufferInfo: jest.fn().mockResolvedValue({
    bufferId: 'off_audio',
    kind: 'offlinePcmBuffer',
    state: 'immutable',
    sampleRate: 16000,
    channelCount: 1,
    numSamples: 64000,
    durationMs: 4000,
  }),
  getOfflineAudioBufferSamplesSlice: jest.fn(() => new Float32Array(3200)),
}));

jest.mock('../../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../../textbuffer', () => ({
  getPipelineTextBufferInfo: jest.fn().mockResolvedValue({
    bufferId: 'txt_ref',
    kind: 'offlineTextBuffer',
    state: 'immutable',
    utf16Length: 32,
  }),
  getOfflineTextBufferTextSlice: jest
    .fn()
    .mockResolvedValue('alpha beta gamma delta epsilon'),
}));

jest.mock('../../../textbuffer/ids', () => ({
  ...jest.requireActual('../../../textbuffer/ids'),
  resolveOfflineTextBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../../segmentbuffer', () => ({
  getPipelineSegmentBufferInfo: jest.fn((id: string) => {
    if (id === 'seg_out') {
      return Promise.resolve({
        bufferId: 'seg_out',
        kind: 'offlineSegmentBuffer',
        state: 'immutable',
        segmentCount: 0,
      });
    }

    return Promise.resolve({
      bufferId: 'seg_anchor',
      kind: 'offlineSegmentBuffer',
      state: 'immutable',
      segmentCount: 2,
    });
  }),
  getOfflineSegmentBufferSegments: jest.fn().mockResolvedValue([
    {
      id: 'seg_anchor_0',
      kind: 'speech',
      sourceAudioBufferId: 'off_audio',
      startSample: 0,
      endSample: 16000,
      sampleRate: 16000,
      durationUs: 1_000_000,
    },
    {
      id: 'seg_anchor_1',
      kind: 'speech',
      sourceAudioBufferId: 'off_audio',
      startSample: 16000,
      endSample: 32000,
      sampleRate: 16000,
      durationUs: 1_000_000,
    },
  ]),
  createEmptyLiveSegmentBuffer: jest.fn().mockResolvedValue({
    bufferId: 'seg_live_out',
  }),
  appendLiveSegment: jest.fn().mockResolvedValue({
    segmentId: 'seg_align_0',
    segmentIndex: 0,
  }),
  finalizeLiveSegmentBuffer: jest.fn().mockResolvedValue(undefined),
  releasePipelineSegmentBuffer: jest.fn().mockResolvedValue(undefined),
}));

jest.mock('../../../segmentbuffer/ids', () => ({
  ...jest.requireActual('../../../segmentbuffer/ids'),
  resolveOfflineSegmentBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../../segmentbuffer/populateOfflineSegmentBuffer', () => ({
  ...jest.requireActual('../../../segmentbuffer/populateOfflineSegmentBuffer'),
  populateOfflineSegmentBufferIfEmpty: jest.fn().mockResolvedValue(undefined),
}));
jest.mock('../../../segment', () => ({
  createSegmentLinkMap: jest
    .fn()
    .mockResolvedValue({ linkMapId: 'slm_chunked_1' }),
  addSegmentLink: jest.fn().mockResolvedValue({ linkId: 'lnk_1' }),
}));

import { resolveAlignmentPackProfile } from '../../modelProfiles';
import { runAccurateChunkedForcedCtc } from '../driver';
import SherpaOnnx from '../../../NativeSherpaOnnx';

const segmentbuffer = jest.requireMock('../../../segmentbuffer') as {
  appendLiveSegment: jest.Mock;
};
const native = SherpaOnnx as unknown as {
  alignAccurateForcedCtcFromPcm: jest.Mock;
};
const segment = jest.requireMock('../../../segment') as {
  createSegmentLinkMap: jest.Mock;
  addSegmentLink: jest.Mock;
};

describe('chunkedForcedCtc/driver pipeline', () => {
  beforeEach(() => {
    jest.clearAllMocks();
    segment.createSegmentLinkMap.mockResolvedValue({
      linkMapId: 'slm_chunked_1',
    });
    segment.addSegmentLink.mockResolvedValue({ linkId: 'lnk_1' });
  });

  afterEach(() => {
    jest.restoreAllMocks();
  });

  test('advances cursor across anchors and writes global timestamps', async () => {
    let fakeNow = 10_000;
    const nowSpy = jest.spyOn(Date, 'now').mockImplementation(() => {
      fakeNow += 5;
      return fakeNow;
    });
    const onProgress = jest.fn();

    const out = await runAccurateChunkedForcedCtc({
      textIn: 'txt_ref',
      audioIn: 'off_audio',
      segmentOut: 'seg_out',
      anchorSegmentBuffer: 'seg_anchor',
      native: {
        instanceId: 'alignment_t',
        profile: resolveAlignmentPackProfile('/m'),
      },
      granularity: 'word',
      language: 'en',
      onProgress,
    });

    nowSpy.mockRestore();

    expect(out.outputSegmentBufferId).toBe('seg_out');
    expect(out.segmentsWritten).toBe(5);
    expect(out.linkMap).toEqual({ linkMapId: 'slm_chunked_1' });
    expect(out.warnings).toBeUndefined();

    expect(native.alignAccurateForcedCtcFromPcm).toHaveBeenNthCalledWith(
      1,
      'alignment_t',
      expect.any(String),
      {
        audioBufferId: 'off_audio',
        startSample: 0,
        sampleCount: 16000,
      },
      16000,
      'word',
      'en'
    );
    expect(onProgress).toHaveBeenCalledTimes(2);
    expect(onProgress).toHaveBeenNthCalledWith(
      1,
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 2,
        fraction: 0,
        currentSegmentDurationUs: 1_000_000,
      })
    );
    expect(onProgress).toHaveBeenNthCalledWith(
      2,
      expect.objectContaining({
        currentSegment: 1,
        totalSegments: 2,
        fraction: 0.5,
        currentSegmentDurationUs: 1_000_000,
      })
    );

    const firstElapsed = onProgress.mock.calls[0][0].elapsedMs as number;
    const secondElapsed = onProgress.mock.calls[1][0].elapsedMs as number;
    expect(secondElapsed).toBeGreaterThanOrEqual(firstElapsed);

    const firstProgressCallOrder = onProgress.mock.invocationCallOrder[0];
    const secondProgressCallOrder = onProgress.mock.invocationCallOrder[1];
    const firstNativeCallOrder =
      native.alignAccurateForcedCtcFromPcm.mock.invocationCallOrder[0];
    const secondNativeCallOrder =
      native.alignAccurateForcedCtcFromPcm.mock.invocationCallOrder[1];

    expect(firstProgressCallOrder).toBeDefined();
    expect(secondProgressCallOrder).toBeDefined();
    expect(firstNativeCallOrder).toBeDefined();
    expect(secondNativeCallOrder).toBeDefined();
    expect(firstProgressCallOrder!).toBeLessThan(firstNativeCallOrder!);
    expect(secondProgressCallOrder!).toBeLessThan(secondNativeCallOrder!);

    expect(segmentbuffer.appendLiveSegment).toHaveBeenCalledTimes(5);
    expect(segment.createSegmentLinkMap).toHaveBeenCalledWith({
      textBufferId: 'txt_ref',
      audioBufferId: 'off_audio',
    });
    expect(segment.addSegmentLink).toHaveBeenCalledTimes(5);
    for (const [, link] of segment.addSegmentLink.mock.calls) {
      expect(link).not.toHaveProperty('confidence');
    }
    expect(segmentbuffer.appendLiveSegment).toHaveBeenNthCalledWith(
      1,
      'seg_live_out',
      expect.objectContaining({
        startSample: 0,
        endSample: 1280,
        payload: expect.objectContaining({ text: 'alpha' }),
      })
    );

    expect(segmentbuffer.appendLiveSegment).toHaveBeenNthCalledWith(
      3,
      'seg_live_out',
      expect.objectContaining({
        startSample: 16000,
        endSample: 17120,
        payload: expect.objectContaining({ text: 'gamma' }),
      })
    );
  });

  test('fails deterministically when link map creation fails', async () => {
    segment.createSegmentLinkMap.mockRejectedValueOnce(
      new Error('SEGMENT_LINK_MAP_NOT_FOUND: fail')
    );

    await expect(
      runAccurateChunkedForcedCtc({
        textIn: 'txt_ref',
        audioIn: 'off_audio',
        segmentOut: 'seg_out',
        anchorSegmentBuffer: 'seg_anchor',
        native: {
          instanceId: 'alignment_t',
          profile: resolveAlignmentPackProfile('/m'),
        },
        granularity: 'word',
        language: 'en',
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_LINKER_FAILED' });
  });
});
