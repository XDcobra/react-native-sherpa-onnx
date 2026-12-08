jest.mock('../../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment.onnx' },
    }),
    alignAccurateFromPcm: jest
      .fn()
      .mockResolvedValueOnce({
        subtitles: [{ text: 'hello world', start: 0.00125, end: 0.0125 }],
        timingMode: 'accurate',
      })
      .mockResolvedValueOnce({
        subtitles: [{ text: 'again', start: 0, end: 0.009375 }],
        timingMode: 'accurate',
      }),
  },
}));

jest.mock('../../../utils', () => ({
  resolveBundledAssetPath: jest
    .fn()
    .mockResolvedValue('/resolved/alignment-bundle'),
}));

jest.mock('../../../detect', () => ({
  resolveFileSourceForModelInit: jest
    .fn()
    .mockResolvedValue('/resolved/alignment-bundle'),
}));

jest.mock('../../../audiobuffer', () => ({
  resolvePipelineAudioBufferId: jest.fn((id: string) => id),
  getPipelineAudioBufferInfo: jest.fn().mockResolvedValue({
    bufferId: 'off_audio',
    kind: 'offlinePcmBuffer',
    state: 'immutable',
    sampleRate: 16000,
    channelCount: 1,
    numSamples: 64000,
    durationMs: 4000,
  }),
}));

jest.mock('../../../textbuffer', () => ({
  resolveOfflineTextBufferId: jest.fn((id: string) => id),
  getPipelineTextBufferInfo: jest.fn((id: string) => {
    if (id === 'txt_ref') {
      return Promise.resolve({
        bufferId: 'txt_ref',
        kind: 'offlineTextBuffer',
        state: 'immutable',
        utf16Length: 17,
      });
    }
    return Promise.resolve({
      bufferId: 'txt_hyp',
      kind: 'offlineTextBuffer',
      state: 'immutable',
      tokenCount: 3,
      timestampCount: 4,
    });
  }),
  getOfflineTextBufferTextSlice: jest
    .fn()
    .mockResolvedValue('hello world again'),
}));

jest.mock('../../../segmentbuffer', () => ({
  resolveOfflineSegmentBufferId: jest.fn((id: string) => id),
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
    info: {
      bufferId: 'seg_live_out',
      kind: 'liveSegmentBuffer',
      state: 'recording',
      segmentCount: 0,
      totalSegmentsWritten: 0,
      spool: { mode: 'off', enabled: false, ready: true, bytes: 0 },
    },
    unsubscribeEvents: jest.fn(),
  }),
  appendLiveSegment: jest.fn().mockResolvedValue({
    segmentId: 'seg_global',
    segmentIndex: 0,
  }),
  finalizeLiveSegmentBuffer: jest.fn().mockResolvedValue(undefined),
  populateOfflineSegmentBufferIfEmpty: jest.fn().mockResolvedValue(undefined),
  releasePipelineSegmentBuffer: jest.fn().mockResolvedValue(undefined),
}));

jest.mock('../../linker/linker', () => ({
  runLinker: jest.fn().mockResolvedValue({
    version: 0,
    status: 'ok',
    mappingUnits: [
      {
        anchorSegmentId: 'seg_anchor_0',
        anchorStartSample: 0,
        anchorEndSample: 16000,
        referenceStartToken: 0,
        referenceEndToken: 2,
        refRange: { startCharIndex: 0, endCharIndex: 11 },
        hypRange: { startCharIndex: 0, endCharIndex: 11 },
        audioRange: { startUs: 0, endUs: 900_000 },
        confidence: 0.9,
      },
      {
        anchorSegmentId: 'seg_anchor_1',
        anchorStartSample: 16000,
        anchorEndSample: 32000,
        referenceStartToken: 2,
        referenceEndToken: 3,
        refRange: { startCharIndex: 12, endCharIndex: 17 },
        hypRange: { startCharIndex: 12, endCharIndex: 17 },
        audioRange: { startUs: 950_000, endUs: 1_800_000 },
        confidence: 0.89,
      },
    ],
    globalConfidence: 0.895,
    linkMapId: 'link_map_asr',
  }),
}));

import SherpaOnnx from '../../../NativeSherpaOnnx';
import { runAccurateAsrMediated } from '../driver';

const native = SherpaOnnx as unknown as {
  alignAccurateFromPcm: jest.Mock;
};

const segmentbuffer = jest.requireMock('../../../segmentbuffer') as {
  appendLiveSegment: jest.Mock;
  populateOfflineSegmentBufferIfEmpty: jest.Mock;
};

describe('asrMediated/driver pipeline', () => {
  afterEach(() => {
    jest.restoreAllMocks();
  });

  test('runs per-anchor accurate slices and aggregates deterministic output', async () => {
    let fakeNow = 25_000;
    const nowSpy = jest.spyOn(Date, 'now').mockImplementation(() => {
      fakeNow += 7;
      return fakeNow;
    });
    const onProgress = jest.fn();

    const out = await runAccurateAsrMediated({
      textIn: 'txt_ref',
      audioIn: 'off_audio',
      segmentOut: 'seg_out',
      anchorSegmentBuffer: 'seg_anchor',
      hypothesisTextBuffer: 'txt_hyp',
      model: { modelSource: { kind: 'fs', path: '/m' } },
      granularity: 'word',
      language: 'en',
      onProgress,
    });

    nowSpy.mockRestore();

    expect(native.alignAccurateFromPcm).toHaveBeenCalledTimes(2);
    expect(native.alignAccurateFromPcm).toHaveBeenNthCalledWith(
      1,
      '/resolved/alignment.onnx',
      'hello world',
      {
        audioBufferId: 'off_audio',
        startSample: 0,
        sampleCount: 16000,
      },
      16000,
      'word',
      'en',
      undefined,
      undefined,
      undefined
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
      native.alignAccurateFromPcm.mock.invocationCallOrder[0];
    const secondNativeCallOrder =
      native.alignAccurateFromPcm.mock.invocationCallOrder[1];

    expect(firstProgressCallOrder).toBeDefined();
    expect(secondProgressCallOrder).toBeDefined();
    expect(firstNativeCallOrder).toBeDefined();
    expect(secondNativeCallOrder).toBeDefined();
    expect(firstProgressCallOrder!).toBeLessThan(firstNativeCallOrder!);
    expect(secondProgressCallOrder!).toBeLessThan(secondNativeCallOrder!);

    expect(
      segmentbuffer.populateOfflineSegmentBufferIfEmpty
    ).toHaveBeenCalledWith('seg_out', 'seg_live_out', 'fullIfSpooled');

    expect(segmentbuffer.appendLiveSegment).toHaveBeenCalledTimes(2);
    expect(out).toMatchObject({
      outputSegmentBufferId: 'seg_out',
      segmentsWritten: 2,
      linkMap: { linkMapId: 'link_map_asr' },
    });
  });
  // The model runs once per anchor and only the first run builds the session: a cold call is
  // cold whichever run built it.
  test.each([
    { first: true, second: false, expected: true },
    { first: false, second: false, expected: false },
  ])(
    'sessionCreated is $expected when the native runs report $first then $second',
    async ({ first, second, expected }) => {
      native.alignAccurateFromPcm.mockReset();
      native.alignAccurateFromPcm
        .mockResolvedValueOnce({
          subtitles: [{ text: 'hello world', start: 0.00125, end: 0.0125 }],
          timingMode: 'accurate',
          sessionCreated: first,
        })
        .mockResolvedValueOnce({
          subtitles: [{ text: 'again', start: 0, end: 0.009375 }],
          timingMode: 'accurate',
          sessionCreated: second,
        });

      const out = await runAccurateAsrMediated({
        textIn: 'txt_ref',
        audioIn: 'off_audio',
        segmentOut: 'seg_out',
        anchorSegmentBuffer: 'seg_anchor',
        hypothesisTextBuffer: 'txt_hyp',
        model: { modelSource: { kind: 'fs', path: '/m' } },
        granularity: 'word',
        language: 'en',
      });

      expect(native.alignAccurateFromPcm).toHaveBeenCalledTimes(2);
      expect(out.sessionCreated).toBe(expected);
    }
  );
});
