jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment.onnx' },
    }),
    alignAccurateFromPcm: jest.fn().mockResolvedValue({
      subtitles: [{ text: 'alpha', start: 0, end: 0.05 }],
      timingMode: 'accurate',
    }),
    alignAccurateForcedCtcFromPcm: jest.fn().mockResolvedValue({
      tokens: [{ text: 'alpha', startMs: 0, endMs: 50 }],
      consumedTokenCount: 1,
      diagnostics: { ctcBlankRatio: 0.1, framesProcessed: 3200 },
    }),
  },
}));

jest.mock('../../utils', () => ({
  resolveBundledAssetPath: jest
    .fn()
    .mockResolvedValue('/resolved/alignment-bundle'),
}));

jest.mock('../../audiobuffer', () => ({
  getPipelineAudioBufferInfo: jest.fn().mockResolvedValue({
    bufferId: 'off_audio',
    kind: 'offlinePcmBuffer',
    state: 'immutable',
    sampleRate: 16000,
    channelCount: 1,
    numSamples: 32000,
    durationMs: 2000,
  }),
}));

jest.mock('../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../textbuffer', () => ({
  getPipelineTextBufferInfo: jest.fn().mockResolvedValue({
    bufferId: 'txt_ref',
    kind: 'offlineTextBuffer',
    state: 'immutable',
    utf16Length: 10,
  }),
  getOfflineTextBufferTextSlice: jest.fn().mockResolvedValue('alpha beta'),
}));

jest.mock('../../textbuffer/ids', () => ({
  ...jest.requireActual('../../textbuffer/ids'),
  resolveOfflineTextBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../segmentbuffer', () => ({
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
      endSample: 16000,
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

jest.mock('../../segmentbuffer/ids', () => ({
  ...jest.requireActual('../../segmentbuffer/ids'),
  resolveOfflineSegmentBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../segmentbuffer/populateOfflineSegmentBuffer', () => ({
  ...jest.requireActual('../../segmentbuffer/populateOfflineSegmentBuffer'),
  populateOfflineSegmentBufferIfEmpty: jest.fn().mockResolvedValue(undefined),
}));
jest.mock('../../segment', () => ({
  createSegmentLinkMap: jest
    .fn()
    .mockResolvedValue({ linkMapId: 'slm_native_error_1' }),
  addSegmentLink: jest.fn().mockResolvedValue({ linkId: 'lnk_native_error_1' }),
}));

jest.mock('../linker/linker', () => ({
  runLinker: jest.fn().mockResolvedValue({
    version: 0,
    status: 'ok',
    mappingUnits: [
      {
        anchorSegmentId: 'seg_anchor_0',
        anchorStartSample: 0,
        anchorEndSample: 16000,
        referenceStartToken: 0,
        referenceEndToken: 1,
        refRange: { startCharIndex: 0, endCharIndex: 5 },
        hypRange: { startCharIndex: 0, endCharIndex: 5 },
        audioRange: { startUs: 0, endUs: 500_000 },
        confidence: 0.9,
      },
    ],
    globalConfidence: 0.9,
  }),
}));

import { resolveAlignmentPackProfile } from '../modelProfiles';
import SherpaOnnx from '../../NativeSherpaOnnx';
import { runAccurateAsrMediated } from '../asrMediated/driver';
import { runAccurateChunkedForcedCtc } from '../chunkedForcedCtc/driver';

describe('alignment/native bridge error mapping', () => {
  beforeEach(() => {
    jest.clearAllMocks();
  });

  test('propagates ALIGNMENT_INSTANCE_NOT_FOUND from native accurate slice call', async () => {
    const native = SherpaOnnx as unknown as {
      alignAccurateFromPcm: jest.Mock;
    };
    native.alignAccurateFromPcm.mockRejectedValueOnce(
      Object.assign(
        new Error(
          'ALIGNMENT_INSTANCE_NOT_FOUND: the alignment engine has been destroyed'
        ),
        {
          code: 'ALIGNMENT_INSTANCE_NOT_FOUND',
        }
      )
    );

    await expect(
      runAccurateAsrMediated({
        textIn: 'txt_ref',
        audioIn: 'off_audio',
        segmentOut: 'seg_out',
        anchorSegmentBuffer: 'seg_anchor',
        hypothesisTextBuffer: 'txt_hyp',
        native: {
          instanceId: 'alignment_t',
          profile: resolveAlignmentPackProfile('/m'),
        },
        granularity: 'word',
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_INSTANCE_NOT_FOUND' });
  });

  test('propagates OFFLINE_OOM from native forced-ctc call', async () => {
    const native = SherpaOnnx as unknown as {
      alignAccurateForcedCtcFromPcm: jest.Mock;
    };
    native.alignAccurateForcedCtcFromPcm.mockRejectedValueOnce(
      Object.assign(
        new Error('ALIGNMENT_OUT_OF_MEMORY: native out of memory'),
        {
          code: 'ALIGNMENT_OUT_OF_MEMORY',
        }
      )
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
      })
    ).rejects.toMatchObject({
      code: 'ALIGNMENT_OUT_OF_MEMORY',
      // The native text already starts with the code; it is not added twice.
      message: 'ALIGNMENT_OUT_OF_MEMORY: native out of memory',
    });
  });

  test('maps unknown native forced-ctc failures to ALIGNMENT_NATIVE_UNKNOWN', async () => {
    const native = SherpaOnnx as unknown as {
      alignAccurateForcedCtcFromPcm: jest.Mock;
    };
    native.alignAccurateForcedCtcFromPcm.mockRejectedValueOnce(
      new Error('bridge crashed unexpectedly')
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
      })
    ).rejects.toMatchObject({ code: 'ALIGNMENT_NATIVE_UNKNOWN' });
  });
});
