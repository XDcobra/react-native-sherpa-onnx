jest.mock('../../linker/linker', () => ({
  runLinker: jest.fn().mockRejectedValue(
    Object.assign(new Error('missing timestamps'), {
      code: 'ALIGNMENT_ASR_HYPOTHESIS_MISSING_TIMESTAMPS',
    })
  ),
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
    numSamples: 64000,
    durationMs: 4000,
  }),
}));

jest.mock('../../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../../textbuffer', () => ({
  getPipelineTextBufferInfo: jest.fn(() =>
    Promise.resolve({
      bufferId: 'txt_ref',
      kind: 'offlineTextBuffer',
      state: 'immutable',
      utf16Length: 5,
    })
  ),
  getOfflineTextBufferTextSlice: jest.fn().mockResolvedValue('hello'),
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
  getOfflineSegmentBufferSegments: jest.fn(),
  createEmptyLiveSegmentBuffer: jest.fn(),
  appendLiveSegment: jest.fn(),
  finalizeLiveSegmentBuffer: jest.fn(),
  releasePipelineSegmentBuffer: jest.fn().mockResolvedValue(undefined),
}));

jest.mock('../../../segmentbuffer/ids', () => ({
  ...jest.requireActual('../../../segmentbuffer/ids'),
  resolveOfflineSegmentBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../../segmentbuffer/populateOfflineSegmentBuffer', () => ({
  ...jest.requireActual('../../../segmentbuffer/populateOfflineSegmentBuffer'),
  populateOfflineSegmentBufferIfEmpty: jest.fn(),
}));

jest.mock('../../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment.onnx' },
    }),
    alignAccurateFromPcm: jest.fn(),
  },
}));

import { resolveAlignmentPackProfile } from '../../modelProfiles';
import { runAccurateAsrMediated } from '../driver';

describe('asrMediated/missing-timestamps', () => {
  test('propagates ALIGNMENT_ASR_HYPOTHESIS_MISSING_TIMESTAMPS', async () => {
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
    ).rejects.toMatchObject({
      code: 'ALIGNMENT_ASR_HYPOTHESIS_MISSING_TIMESTAMPS',
    });
  });
});
