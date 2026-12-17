jest.mock('../../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    detectAlignmentModel: jest.fn().mockResolvedValue({
      success: true,
      paths: { model: '/resolved/alignment.onnx' },
    }),
    alignAccurateFromPcm: jest
      .fn()
      .mockRejectedValue(
        Object.assign(new Error('boom'), { code: 'E_SOMETHING_NATIVE' })
      ),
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
}));

jest.mock('../../../audiobuffer/ids', () => ({
  ...jest.requireActual('../../../audiobuffer/ids'),
  resolvePipelineAudioBufferId: jest.fn((id: string) => id),
}));

jest.mock('../../../textbuffer', () => ({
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

import { resolveAlignmentPackProfile } from '../../modelProfiles';
import SherpaOnnx from '../../../NativeSherpaOnnx';
import { runAccurateAsrMediated } from '../driver';

const native = SherpaOnnx as unknown as {
  alignAccurateFromPcm: jest.Mock;
};

describe('asrMediated/driver native errors', () => {
  test.each(['ALIGNMENT_NATIVE_UNKNOWN', 'AUDIO_BUFFER_SOURCE_MODIFIED'])(
    'maps a native rejection to %s',
    async (code) => {
      if (code === 'AUDIO_BUFFER_SOURCE_MODIFIED') {
        native.alignAccurateFromPcm.mockRejectedValueOnce(
          Object.assign(new Error('source changed'), { code })
        );
      }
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
          language: 'en',
        })
      ).rejects.toMatchObject({ code });
      expect(native.alignAccurateFromPcm).toHaveBeenCalled();
    }
  );

  test('a run that failed off cpu keeps ALIGNMENT_PROVIDER_FAILED and userInfo.provider', async () => {
    native.alignAccurateFromPcm.mockRejectedValueOnce(
      Object.assign(
        new Error(
          'ALIGNMENT_PROVIDER_FAILED: Run failed (execution provider coreml)'
        ),
        {
          code: 'ALIGNMENT_PROVIDER_FAILED',
          userInfo: { provider: 'coreml' },
        }
      )
    );
    const err = await runAccurateAsrMediated({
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
      language: 'en',
    }).catch((e: unknown) => e);
    expect(err).toMatchObject({
      code: 'ALIGNMENT_PROVIDER_FAILED',
      message:
        'ALIGNMENT_PROVIDER_FAILED: Run failed (execution provider coreml)',
      userInfo: { provider: 'coreml' },
    });
  });
});
