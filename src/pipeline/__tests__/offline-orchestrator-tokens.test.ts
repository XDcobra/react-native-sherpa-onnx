jest.mock('../../audiobuffer', () => ({
  appendOfflineToLiveAudioBuffer: jest.fn(),
  appendSamplesToLiveAudioBuffer: jest.fn(),
  createSdkSpoolLiveAudioBuffer: jest.fn(),
  createEmptyOfflineAudioBuffer: jest.fn(),
  createOfflineAudioBufferFromSamples: jest.fn(),
  finalizeLiveAudioBuffer: jest.fn(),
  getOfflineAudioBufferSamplesSlice: jest.fn(),
  getPipelineAudioBufferInfo: jest.fn(),
  releasePipelineAudioBuffer: jest.fn(),
  transferOfflineAudioBufferFromLive: jest.fn(),
}));

jest.mock('../../segment', () => ({
  getSegments: jest.fn(),
  segmentOfflineBuffer: jest.fn(),
}));

jest.mock('../../textbuffer', () => ({
  createEmptyOfflineTextBuffer: jest.fn(),
  createOfflineTextBufferFromText: jest.fn(),
  getOfflineTextBufferTextSlice: jest.fn(),
  getOfflineTextBufferTokensSlice: jest.fn(),
  getOfflineTextBufferTimestampsSlice: jest.fn(),
  getOfflineTextBufferDurationsSlice: jest.fn(),
  getOfflineTextBufferLang: jest.fn(),
  getOfflineTextBufferEmotion: jest.fn(),
  getOfflineTextBufferEvent: jest.fn(),
  getPipelineTextBufferInfo: jest.fn(),
  releasePipelineTextBuffer: jest.fn(),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: { resolveAppBaseDir: jest.fn() },
}));

import { runOfflineAudioToTextPipeline } from '../offlineOrchestrator';
import { joinSegmentTokenInfo, pickDominantLabels } from '../segmentTokens';
import type { AudioToTextSegmentResult } from '../offlineOrchestrator';

type PartOutput = {
  text: string;
  tokens: string[];
  timestampsUs: number[];
  durationsUs: number[];
  lang?: string;
  emotion?: string;
  event?: string;
};

describe('offline audio-to-text orchestration: tokens and timestamps', () => {
  const audio = jest.requireMock('../../audiobuffer') as any;
  const segment = jest.requireMock('../../segment') as any;
  const text = jest.requireMock('../../textbuffer') as any;

  function speechSegment(
    index: number,
    startOffset: number,
    endOffset: number
  ) {
    return {
      segmentId: `sp_${index}`,
      domain: 'speech',
      startOffset,
      endOffset,
      reason: 'vad_boundary',
      source: 'segmentation_engine',
      createdAtMs: 0,
      segmentIndex: index,
      sourceAudioBufferId: 'off_input',
      sampleRate: 16000,
      durationUs: Math.round(((endOffset - startOffset) * 1e6) / 16000),
    };
  }

  /** Each consumer call writes the next part output to its own temp buffer. */
  function setUpParts(parts: PartOutput[]) {
    let created = 0;
    text.createEmptyOfflineTextBuffer.mockImplementation(async () => {
      const id = `txt_part_${created++}`;
      return { bufferId: id, info: { bufferId: id } };
    });
    const partOf = (id: string) => parts[Number(id.replace('txt_part_', ''))]!;
    text.getPipelineTextBufferInfo.mockImplementation(async (id: string) => {
      const p = partOf(id);
      return {
        bufferId: id,
        kind: 'offlineTextBuffer',
        state: 'immutable',
        utf16Length: p.text.length,
        tokenCount: p.tokens.length,
        timestampCount: p.timestampsUs.length,
        durationCount: p.durationsUs.length,
        spatialSpanCount: 0,
        hasLang: !!p.lang,
        hasEmotion: !!p.emotion,
        hasEvent: !!p.event,
        hasSpatialSpans: false,
      };
    });
    text.getOfflineTextBufferTextSlice.mockImplementation(
      async (id: string) => partOf(id).text
    );
    text.getOfflineTextBufferTokensSlice.mockImplementation(
      async (id: string) => partOf(id).tokens
    );
    text.getOfflineTextBufferTimestampsSlice.mockImplementation(
      async (id: string) => partOf(id).timestampsUs
    );
    text.getOfflineTextBufferDurationsSlice.mockImplementation(
      async (id: string) => partOf(id).durationsUs
    );
    text.getOfflineTextBufferLang.mockImplementation(
      async (id: string) => partOf(id).lang ?? ''
    );
    text.getOfflineTextBufferEmotion.mockImplementation(
      async (id: string) => partOf(id).emotion ?? ''
    );
    text.getOfflineTextBufferEvent.mockImplementation(
      async (id: string) => partOf(id).event ?? ''
    );
  }

  beforeEach(() => {
    jest.clearAllMocks();
    audio.getPipelineAudioBufferInfo.mockResolvedValue({
      bufferId: 'off_input',
      kind: 'offlinePcmBuffer',
      state: 'immutable',
      sampleRate: 16000,
      channelCount: 1,
      numSamples: 80000,
      durationMs: 5000,
    });
    audio.getOfflineAudioBufferSamplesSlice.mockReturnValue(
      new Float32Array(4)
    );
    audio.createOfflineAudioBufferFromSamples.mockReturnValue({
      bufferId: 'off_tmp_in',
      info: { bufferId: 'off_tmp_in' },
    });
    audio.releasePipelineAudioBuffer.mockResolvedValue(undefined);
    text.releasePipelineTextBuffer.mockResolvedValue(undefined);
    text.createOfflineTextBufferFromText.mockResolvedValue({
      bufferId: 'txt_final',
      info: { bufferId: 'txt_final' },
    });
    segment.segmentOfflineBuffer.mockResolvedValue({
      segmentBufferId: 'seg_off_derived',
      domain: 'speech',
      parentBufferId: 'off_input',
    });
    // Parts start at 1 s and 3 s of the input.
    segment.getSegments.mockResolvedValue([
      speechSegment(0, 16000, 32000),
      speechSegment(1, 48000, 64000),
    ]);
  });

  it('maps per-part token timestamps to whole-input time', async () => {
    setUpParts([
      {
        text: 'hello world ',
        tokens: ['hello', ' world'],
        timestampsUs: [100_003, 500_000],
        durationsUs: [300_000, 400_017],
      },
      {
        text: 'again',
        tokens: ['again'],
        timestampsUs: [250_000],
        durationsUs: [500_000],
      },
    ]);
    const seen: AudioToTextSegmentResult[] = [];

    const result = await runOfflineAudioToTextPipeline(
      'off_input',
      jest.fn().mockResolvedValue(undefined),
      { segmentation: { mode: 'auto' }, onSegment: (s) => seen.push(s) }
    );

    expect(result.status).toBe('complete');
    expect(result.segmentMappings[0]).toMatchObject({
      tokens: ['hello', ' world'],
      durationsUs: [300_000, 400_017],
      timestampsUs: [1_100_003, 1_500_000],
    });
    expect(result.segmentMappings[1]!.timestampsUs).toEqual([3_250_000]);
    expect(seen.map((s) => s.tokens)).toEqual([['hello', ' world'], ['again']]);
    expect(seen[1]!.timestampsUs).toEqual([3_250_000]);
    expect(seen[1]!.startUs).toBe(3_000_000);

    const joined = joinSegmentTokenInfo(result.segmentMappings);
    expect(joined.tokens).toEqual(['hello', ' world', 'again']);
    expect(joined.timestampsUs).toEqual([1_100_003, 1_500_000, 3_250_000]);
    expect(joined.durationsUs).toEqual([300_000, 400_017, 500_000]);
  });

  it('drops timestamps of a part whose count does not match its tokens', async () => {
    setUpParts([
      {
        text: 'a b',
        tokens: ['a', ' b'],
        timestampsUs: [100_000],
        durationsUs: [],
      },
      { text: '', tokens: [], timestampsUs: [], durationsUs: [] },
    ]);

    const result = await runOfflineAudioToTextPipeline(
      'off_input',
      jest.fn().mockResolvedValue(undefined),
      { segmentation: { mode: 'auto' } }
    );

    expect(result.segmentMappings[0]!.tokens).toEqual(['a', ' b']);
    expect(result.segmentMappings[0]!.timestampsUs).toBeUndefined();
    expect(result.segmentMappings[0]!.durationsUs).toBeUndefined();
    expect(result.segmentMappings[1]!.tokens).toBeUndefined();
    expect(text.getOfflineTextBufferTimestampsSlice).not.toHaveBeenCalled();
  });

  it('keeps lang, emotion and event of each part', async () => {
    setUpParts([
      {
        text: 'hello ',
        tokens: [],
        timestampsUs: [],
        durationsUs: [],
        lang: '<|en|>',
        emotion: '<|HAPPY|>',
        event: '<|Speech|>',
      },
      {
        text: 'hallo',
        tokens: [],
        timestampsUs: [],
        durationsUs: [],
        lang: '<|de|>',
      },
    ]);
    const seen: AudioToTextSegmentResult[] = [];

    const result = await runOfflineAudioToTextPipeline(
      'off_input',
      jest.fn().mockResolvedValue(undefined),
      { segmentation: { mode: 'auto' }, onSegment: (s) => seen.push(s) }
    );

    expect(result.segmentMappings[0]).toMatchObject({
      lang: '<|en|>',
      emotion: '<|HAPPY|>',
      event: '<|Speech|>',
      durationUs: 1_000_000,
    });
    expect(result.segmentMappings[1]!.lang).toBe('<|de|>');
    expect(result.segmentMappings[1]).not.toHaveProperty('emotion');
    expect(result.segmentMappings[1]).not.toHaveProperty('event');
    expect(seen[0]).toMatchObject({ lang: '<|en|>', emotion: '<|HAPPY|>' });
    expect(seen[1]).not.toHaveProperty('emotion');
    expect(text.getOfflineTextBufferEmotion).toHaveBeenCalledTimes(1);
  });

  it('leaves lang, emotion and event out when no part has them', async () => {
    setUpParts([
      { text: 'a', tokens: [], timestampsUs: [], durationsUs: [] },
      { text: 'b', tokens: [], timestampsUs: [], durationsUs: [] },
    ]);
    const result = await runOfflineAudioToTextPipeline(
      'off_input',
      jest.fn().mockResolvedValue(undefined),
      { segmentation: { mode: 'auto' } }
    );
    expect(result.segmentMappings[0]).not.toHaveProperty('lang');
    expect(text.getOfflineTextBufferLang).not.toHaveBeenCalled();
  });
});

describe('pickDominantLabels', () => {
  it('takes the value covering the most audio time', () => {
    expect(
      pickDominantLabels([
        { lang: 'en', durationUs: 1000000 },
        { lang: 'de', durationUs: 3000000 },
        { lang: 'en', durationUs: 1500000 },
      ])
    ).toEqual({ lang: 'de' });
  });

  it('sums the time of parts that share a value', () => {
    expect(
      pickDominantLabels([
        { emotion: 'a', durationUs: 2000000 },
        { emotion: 'b', durationUs: 3000000 },
        { emotion: 'a', durationUs: 2000000 },
      ])
    ).toEqual({ emotion: 'a' });
  });

  it('picks the earliest part on a tie', () => {
    expect(
      pickDominantLabels([
        { event: 'x', durationUs: 1000000 },
        { event: 'y', durationUs: 1000000 },
      ])
    ).toEqual({ event: 'x' });
  });

  it('ignores parts without a value and returns {} when none has one', () => {
    expect(
      pickDominantLabels([
        { durationUs: 9000000 },
        { lang: 'fr', durationUs: 100000 },
      ])
    ).toEqual({ lang: 'fr' });
    expect(pickDominantLabels([{ durationUs: 1000 }, {}])).toEqual({});
    expect(pickDominantLabels([])).toEqual({});
  });
});

describe('joinSegmentTokenInfo', () => {
  it('keeps timestamps only when every part with tokens has them', () => {
    const joined = joinSegmentTokenInfo([
      { tokens: ['a'], timestampsUs: [1_000_000], durationsUs: [200_000] },
      { tokens: ['b'] },
      {},
    ]);
    expect(joined).toEqual({
      tokens: ['a', 'b'],
      timestampsUs: [],
      durationsUs: [],
    });
  });

  it('ignores parts without tokens (skipped or silent parts)', () => {
    const joined = joinSegmentTokenInfo([
      {},
      { tokens: [] },
      {
        tokens: ['x', 'y'],
        timestampsUs: [2_000_000, 2_500_000],
        durationsUs: [100_000, 100_000],
      },
    ]);
    expect(joined).toEqual({
      tokens: ['x', 'y'],
      timestampsUs: [2_000_000, 2_500_000],
      durationsUs: [100_000, 100_000],
    });
  });

  it('returns empty arrays when no part has tokens', () => {
    expect(joinSegmentTokenInfo([])).toEqual({
      tokens: [],
      timestampsUs: [],
      durationsUs: [],
    });
  });
});
