jest.mock('../../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment.onnx' },
    }),
    alignAccurateForcedCtcFromPcm: jest.fn().mockResolvedValue({
      tokens: [],
      consumedTokenCount: 0,
      diagnostics: { ctcBlankRatio: 1, framesProcessed: 1600 },
    }),
  },
}));

jest.mock('../../../utils', () => ({
  resolveBundledAssetPath: jest
    .fn()
    .mockResolvedValue('/resolved/alignment-bundle'),
}));

jest.mock('../../../audiobuffer', () => ({
  getPipelineAudioBufferInfo: jest.fn().mockResolvedValue({
    bufferId: 'off_audio',
    kind: 'offlinePcmBuffer',
    state: 'immutable',
    sampleRate: 16000,
    channelCount: 1,
    numSamples: 16000,
    durationMs: 1000,
  }),
  getOfflineAudioBufferSamplesSlice: jest.fn(() => new Float32Array(1600)),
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
    utf16Length: 24,
  }),
  getOfflineTextBufferTextSlice: jest
    .fn()
    .mockResolvedValue('alpha beta gamma delta'),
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
      segmentCount: 1,
    });
  }),
  getOfflineSegmentBufferSegments: jest.fn().mockResolvedValue([
    {
      id: 'seg_anchor_0',
      kind: 'speech',
      sourceAudioBufferId: 'off_audio',
      startSample: 0,
      endSample: 1600,
      sampleRate: 16000,
      durationUs: 100_000,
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
    .mockResolvedValue({ linkMapId: 'slm_progress_1' }),
  addSegmentLink: jest.fn().mockResolvedValue({ linkId: 'lnk_progress_1' }),
}));

import { resolveAlignmentPackProfile } from '../../modelProfiles';
import { runAccurateChunkedForcedCtc } from '../driver';

describe('chunkedForcedCtc/driver progress', () => {
  test('emits no-progress and residual warnings when anchors consume nothing', async () => {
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
    });

    expect(out.outputSegmentBufferId).toBe('seg_out');
    expect(out.segmentsWritten).toBe(0);
    expect(out.warningCode).toBe('ALIGNMENT_ANCHOR_NO_PROGRESS');
    expect(out.warnings).toEqual(
      expect.arrayContaining([
        expect.objectContaining({ code: 'ALIGNMENT_ANCHOR_NO_PROGRESS' }),
        expect.objectContaining({
          code: 'ALIGNMENT_RESIDUAL_TOKENS_REMAINING',
        }),
      ])
    );
  });

  test('places each anchor on the audio timeline in progress', async () => {
    const onProgress = jest.fn();
    await runAccurateChunkedForcedCtc({
      textIn: 'txt_ref',
      audioIn: 'off_audio',
      segmentOut: 'seg_out',
      anchorSegmentBuffer: 'seg_anchor',
      native: {
        instanceId: 'alignment_t',
        profile: resolveAlignmentPackProfile('/m'),
      },
      granularity: 'word',
      onProgress,
    });

    expect(onProgress).toHaveBeenCalledWith(
      expect.objectContaining({
        currentSegment: 0,
        totalSegments: 1,
        currentSegmentStartUs: 0,
        currentSegmentEndUs: 100_000,
      })
    );
  });
});
