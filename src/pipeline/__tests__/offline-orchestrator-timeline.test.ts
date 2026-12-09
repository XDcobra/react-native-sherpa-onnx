// Segmented audio→audio runs: segment map (`timeline`) and `preserveTiming`.

const mockStore: {
  input: Float32Array;
  appended: number[];
  failSegmentStart: number | null;
  inputChannels: number;
} = {
  input: new Float32Array(0),
  appended: [],
  failSegmentStart: null,
  inputChannels: 1,
};

const MOCK_RATE = 1000;
const mockSeg = { length: 0 };

jest.mock('../../audiobuffer', () => ({
  appendOfflineToLiveAudioBuffer: jest.fn(async () => {
    mockStore.appended.push(...new Float32Array(mockSeg.length).fill(5));
  }),
  appendSamplesToLiveAudioBuffer: jest.fn((_id: string, s: Float32Array) => {
    mockStore.appended.push(...s);
  }),
  createEmptyOfflineAudioBuffer: jest.fn(async () => ({
    bufferId: 'off_tmp_out',
    info: {
      bufferId: 'off_tmp_out',
      kind: 'offlinePcmBuffer',
      sampleRate: MOCK_RATE,
    },
  })),
  createOfflineAudioBufferFromOffline: jest.fn(),
  createOfflineAudioBufferFromSamples: jest.fn((samples: Float32Array) => ({
    bufferId: 'off_tmp_in',
    info: {
      bufferId: 'off_tmp_in',
      kind: 'offlinePcmBuffer',
      sampleRate: MOCK_RATE,
      numSamples: samples.length,
      first: samples[0],
    },
  })),
  finalizeLiveAudioBuffer: jest.fn(async () => 'live_acc'),
  getOfflineAudioBufferSamplesSlice: jest.fn(
    (id: string, start: number, count: number) => {
      if (id === 'off_input')
        return mockStore.input.slice(start, start + count);
      // Segment output: processed audio is 5 everywhere.
      return new Float32Array(count).fill(5);
    }
  ),
  getPipelineAudioBufferInfo: jest.fn(async (id: string) => {
    if (id === 'off_input' || (typeof id === 'object' && id)) {
      return {
        bufferId: 'off_input',
        kind: 'offlinePcmBuffer',
        sampleRate: MOCK_RATE,
        channelCount: mockStore.inputChannels,
        numSamples: mockStore.input.length,
        durationMs: mockStore.input.length / mockStore.inputChannels,
      };
    }
    return {
      bufferId: id,
      kind: 'offlinePcmBuffer',
      sampleRate: MOCK_RATE,
      channelCount: 1,
      numSamples: mockSeg.length,
      durationMs: mockSeg.length,
    };
  }),
  releasePipelineAudioBuffer: jest.fn(async () => {}),
  transferOfflineAudioBufferFromLive: jest.fn(async () => ({
    bufferId: 'off_final',
    info: {
      bufferId: 'off_final',
      kind: 'offlinePcmBuffer',
      sampleRate: MOCK_RATE,
      numSamples: mockStore.appended.length,
    },
  })),
}));

jest.mock('../../audiobuffer/liveCreate', () => ({
  createSdkSpoolLiveAudioBuffer: jest.fn(async () => ({
    bufferId: 'live_acc',
    info: {
      bufferId: 'live_acc',
      kind: 'livePcmBuffer',
      sampleRate: MOCK_RATE,
    },
  })),
}));

jest.mock('../../segment', () => ({
  getSegments: jest.fn(),
  segmentOfflineBuffer: jest.fn(async () => {}),
}));

jest.mock('../../textbuffer', () => ({
  createEmptyOfflineTextBuffer: jest.fn(),
  createOfflineTextBufferFromText: jest.fn(),
  getOfflineTextBufferTextSlice: jest.fn(),
  getPipelineTextBufferInfo: jest.fn(),
  releasePipelineTextBuffer: jest.fn(),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: { resolveAppBaseDir: jest.fn(async () => '/tmp') },
}));

import { runOfflineAudioPipeline } from '../offlineOrchestrator';
import type { OrchestrationConfig } from '../offlineOrchestrator';

const segmentMock = jest.requireMock('../../segment') as {
  getSegments: jest.Mock;
};

function speech(start: number, end: number, index: number) {
  return {
    segmentId: `s${index}`,
    domain: 'speech',
    startOffset: start,
    endOffset: end,
    segmentIndex: index,
    sampleRate: MOCK_RATE,
    durationUs: (end - start) * 1000,
    reason: 'silence',
    source: 'engine',
    createdAtMs: 0,
  };
}

async function run(config: OrchestrationConfig) {
  return runOfflineAudioPipeline(
    'off_input' as never,
    async (segIn) => {
      mockSeg.length = segIn.info.numSamples;
      const first = (segIn.info as unknown as { first: number }).first;
      if (
        mockStore.failSegmentStart !== null &&
        first === mockStore.failSegmentStart
      ) {
        throw new Error('model failed');
      }
    },
    { segmentation: { mode: 'auto' }, ...config }
  );
}

beforeEach(() => {
  mockStore.input = Float32Array.from({ length: 1000 }, (_, i) => i);
  mockStore.appended = [];
  mockStore.failSegmentStart = null;
  mockStore.inputChannels = 1;
  segmentMock.getSegments.mockResolvedValue([
    speech(100, 300, 0),
    speech(500, 700, 1),
  ]);
});

describe('segment map', () => {
  it('without preserveTiming: segments back to back, gaps dropped', async () => {
    const result = await run({});
    expect(result.status).toBe('complete');
    expect(mockStore.appended).toHaveLength(400);
    expect(result.timeline).toEqual([
      expect.objectContaining({
        segmentIndex: 0,
        inputStartSample: 100,
        inputEndSample: 300,
        inputStartUs: 100_000,
        inputEndUs: 300_000,
        outputStartSample: 0,
        numSamples: 200,
        skipped: false,
      }),
      expect.objectContaining({
        segmentIndex: 1,
        inputStartSample: 500,
        outputStartSample: 200,
        numSamples: 200,
      }),
    ]);
  });
});

describe('preserveTiming', () => {
  it("fill 'input' keeps the untouched input between segments", async () => {
    const result = await run({ preserveTiming: { crossfadeUs: 0 } });
    expect(result.status).toBe('complete');
    const out = mockStore.appended;
    expect(out).toHaveLength(1000);
    expect(out[0]).toBe(0);
    expect(out[99]).toBe(99);
    expect(out.slice(100, 300).every((v) => v === 5)).toBe(true);
    expect(out[300]).toBe(300);
    expect(out[499]).toBe(499);
    expect(out.slice(500, 700).every((v) => v === 5)).toBe(true);
    expect(out[999]).toBe(999);
    expect(result.timeline.map((t) => t.outputStartSample)).toEqual([100, 500]);
  });

  it("fill 'silence' leaves the gaps silent", async () => {
    await run({ preserveTiming: { fill: 'silence', crossfadeUs: 0 } });
    const out = mockStore.appended;
    expect(out).toHaveLength(1000);
    expect(out.slice(0, 100).every((v) => v === 0)).toBe(true);
    expect(out.slice(300, 500).every((v) => v === 0)).toBe(true);
    expect(out.slice(700).every((v) => v === 0)).toBe(true);
  });

  it('crossfades the seams (default 10 000 µs)', async () => {
    await run({ preserveTiming: true });
    const out = mockStore.appended;
    expect(out).toHaveLength(1000);
    // 10 frames at 1 kHz: from the input (~100) towards 5.
    expect(out[100]).toBeGreaterThan(5);
    expect(out[100]).toBeLessThan(101);
    expect(out[110]).toBe(5);
    expect(out[299]).toBeGreaterThan(5);
    expect(out[300]).toBe(300);
  });

  it('a skipped segment holds the fill and is marked skipped', async () => {
    mockStore.failSegmentStart = 500;
    const result = await run({
      preserveTiming: { crossfadeUs: 0 },
      errorRecovery: 'skip',
    });
    expect(result.status).toBe('complete');
    const out = mockStore.appended;
    expect(out).toHaveLength(1000);
    expect(out[600]).toBe(600);
    expect(result.timeline[1]).toEqual(
      expect.objectContaining({ skipped: true, outputStartSample: 500 })
    );
  });

  it('partial_result: the failed segment and the rest hold the fill', async () => {
    mockStore.failSegmentStart = 500;
    const result = await run({
      preserveTiming: { crossfadeUs: 0 },
      errorRecovery: 'partial_result',
    });
    expect(result.status).toBe('partial');
    expect(mockStore.appended).toHaveLength(1000);
    expect(mockStore.appended[600]).toBe(600);
    expect(result.timeline).toHaveLength(2);
    expect(result.timeline[1]).toEqual(
      expect.objectContaining({ skipped: true, outputStartSample: 500 })
    );
  });

  it('partial_result without preserveTiming: timeline covers the output only', async () => {
    mockStore.failSegmentStart = 500;
    const result = await run({ errorRecovery: 'partial_result' });
    expect(result.status).toBe('partial');
    expect(mockStore.appended).toHaveLength(200);
    expect(result.timeline).toHaveLength(1);
  });

  it('segments that come out of order are written in input order', async () => {
    segmentMock.getSegments.mockResolvedValue([
      speech(500, 700, 0),
      speech(100, 300, 1),
    ]);
    await run({ preserveTiming: { crossfadeUs: 0 } });
    expect(mockStore.appended).toHaveLength(1000);
    expect(mockStore.appended[200]).toBe(5);
    expect(mockStore.appended[400]).toBe(400);
  });

  it('refuses a stereo input before it writes anything', async () => {
    // numSamples counts interleaved floats: a stereo input would make the
    // writer's output twice as long as the input. It is refused up front.
    mockStore.inputChannels = 2;
    const audiobuffer = jest.requireMock('../../audiobuffer/liveCreate') as {
      createSdkSpoolLiveAudioBuffer: jest.Mock;
    };
    audiobuffer.createSdkSpoolLiveAudioBuffer.mockClear();
    segmentMock.getSegments.mockClear();
    const result = await run({ preserveTiming: { crossfadeUs: 0 } });
    expect(result.status).toBe('failed');
    expect(result.failedSegment?.segmentId).toBe('audio_input_not_mono');
    expect(result.failedSegment?.error).toMatch(/2 channels/);
    expect(segmentMock.getSegments).not.toHaveBeenCalled();
    expect(audiobuffer.createSdkSpoolLiveAudioBuffer).not.toHaveBeenCalled();
    expect(mockStore.appended).toHaveLength(0);
  });

  it('rejects an unknown fill as a failed run', async () => {
    const result = await run({ preserveTiming: { fill: 'noise' as never } });
    expect(result.status).toBe('failed');
    expect(result.failedSegment?.error).toMatch(/preserveTiming.fill/);
  });
});
