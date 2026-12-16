jest.mock('../index', () => ({
  appendSamplesToLiveAudioBuffer: jest.fn(),
  createOfflineAudioBufferFromOffline: jest.fn(),
  finalizeLiveAudioBuffer: jest.fn(),
  getOfflineAudioBufferSamplesSlice: jest.fn(),
  getPipelineAudioBufferInfo: jest.fn(),
  releasePipelineAudioBuffer: jest.fn(),
  transferOfflineAudioBufferFromLive: jest.fn(),
}));

jest.mock('../liveCreate', () => ({
  createSdkSpoolLiveAudioBuffer: jest.fn(),
}));

jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    resolveAppBaseDir: jest.fn(),
  },
}));

import { createOfflineAudioBufferFromRanges } from '../ranges';
import SherpaOnnx from '../../NativeSherpaOnnx';

const SOURCE = 'off_11111111-1111-1111-1111-111111111111';
const RATE = 1000; // 1 frame per 1000 µs keeps the numbers readable.
const SOURCE_FRAMES = 60_000;
const CHUNK = 5 * RATE;

describe('createOfflineAudioBufferFromRanges', () => {
  const audio = jest.requireMock('../index') as Record<string, jest.Mock>;
  const liveCreate = jest.requireMock('../liveCreate') as Record<
    string,
    jest.Mock
  >;
  const native = SherpaOnnx as unknown as { resolveAppBaseDir: jest.Mock };
  const fs = jest.requireMock('@dr.pogodin/react-native-fs') as {
    unlink: jest.Mock;
  };

  const appendedLengths = (): number[] =>
    audio.appendSamplesToLiveAudioBuffer!.mock.calls.map(
      (call) => (call[1] as Float32Array).length
    );

  const sliceCalls = (): Array<[number, number]> =>
    audio.getOfflineAudioBufferSamplesSlice!.mock.calls.map((call) => [
      call[1] as number,
      call[2] as number,
    ]);

  beforeEach(() => {
    jest.clearAllMocks();
    native.resolveAppBaseDir.mockResolvedValue('/tmp/');
    audio.getPipelineAudioBufferInfo!.mockResolvedValue({
      bufferId: SOURCE,
      kind: 'offlinePcmBuffer',
      state: 'immutable',
      sampleRate: RATE,
      channelCount: 1,
      numSamples: SOURCE_FRAMES,
      durationUs: SOURCE_FRAMES * 1000,
    });
    liveCreate.createSdkSpoolLiveAudioBuffer!.mockResolvedValue({
      bufferId: 'live_acc',
      info: { bufferId: 'live_acc', hasActiveSpool: true },
      unsubscribeEvents: jest.fn(),
    });
    audio.getOfflineAudioBufferSamplesSlice!.mockImplementation(
      (_id: string, start: number, count: number) =>
        new Float32Array(Math.max(0, Math.min(count, SOURCE_FRAMES - start)))
    );
    audio.finalizeLiveAudioBuffer!.mockResolvedValue({ bufferId: 'live_acc' });
    audio.releasePipelineAudioBuffer!.mockResolvedValue(undefined);
    audio.transferOfflineAudioBufferFromLive!.mockResolvedValue({
      bufferId: 'off_result',
      info: { bufferId: 'off_result', sampleRate: RATE, channelCount: 1 },
    });
    audio.createOfflineAudioBufferFromOffline!.mockResolvedValue({
      bufferId: 'off_resampled',
      info: { bufferId: 'off_resampled', sampleRate: 16000, channelCount: 1 },
    });
  });

  it('keeps one-frame segment times and ceils fractional boundaries', async () => {
    audio.getPipelineAudioBufferInfo!.mockResolvedValueOnce({
      kind: 'offlinePcmBuffer',
      sampleRate: 16000,
      channelCount: 1,
      numSamples: 4,
    });
    await createOfflineAudioBufferFromRanges(SOURCE, [
      { fromUs: 0, toUs: 62 },
      { fromUs: 126, toUs: 250 },
    ]);
    expect(sliceCalls()).toEqual([
      [0, 1],
      [3, 1],
    ]);
  });

  it('clamps, sorts, merges and drops empty ranges', async () => {
    const result = await createOfflineAudioBufferFromRanges(SOURCE, [
      { fromUs: 30_000_000, toUs: 31_000_000 },
      { fromUs: -500_000, toUs: 1_000_000 }, // clamped to 0
      { fromUs: 500_000, toUs: 2_000_000 }, // overlaps the previous one
      { fromUs: 2_000_000, toUs: 2_500_000 }, // touches it
      { fromUs: 4_000_000, toUs: 4_000_000 }, // empty
      { fromUs: 7_000_000, toUs: 6_000_000 }, // reversed, empty
      { fromUs: 59_000_000, toUs: 90_000_000 }, // clamped to the end
      { fromUs: 70_000_000, toUs: 80_000_000 }, // past the end
    ]);

    expect(result.mapping).toEqual([
      {
        sourceStartUs: 0,
        sourceEndUs: 2_500_000,
        outputStartUs: 0,
        outputEndUs: 2_500_000,
      },
      {
        sourceStartUs: 30_000_000,
        sourceEndUs: 31_000_000,
        outputStartUs: 2_500_000,
        outputEndUs: 3_500_000,
      },
      {
        sourceStartUs: 59_000_000,
        sourceEndUs: 60_000_000,
        outputStartUs: 3_500_000,
        outputEndUs: 4_500_000,
      },
    ]);
    expect(result.bufferId).toBe('off_result');
    expect(liveCreate.createSdkSpoolLiveAudioBuffer).toHaveBeenCalledWith(
      expect.objectContaining({
        sampleRate: RATE,
        channelCount: 1,
        retention: expect.objectContaining({
          mode: 'path',
          path: expect.stringMatching(/^\/tmp\/orch_ranges_.+\.wav$/),
        }),
      })
    );
    expect(audio.transferOfflineAudioBufferFromLive).toHaveBeenCalledWith(
      'live_acc',
      'fullIfSpooled'
    );
    expect(audio.releasePipelineAudioBuffer).not.toHaveBeenCalled();
    expect(fs.unlink).not.toHaveBeenCalled();
  });

  it('copies long ranges in bounded chunks that tile each range exactly', async () => {
    const onProgress = jest.fn();
    await createOfflineAudioBufferFromRanges(
      SOURCE,
      [
        { fromUs: 1_000_000, toUs: 13_500_000 },
        { fromUs: 20_000_000, toUs: 25_000_000 },
      ],
      { onProgress }
    );

    expect(sliceCalls()).toEqual([
      [1000, CHUNK],
      [6000, CHUNK],
      [11_000, 2500],
      [20_000, CHUNK],
    ]);
    for (const [, count] of sliceCalls()) {
      expect(count).toBeLessThanOrEqual(CHUNK);
    }
    const total = appendedLengths().reduce((a, b) => a + b, 0);
    expect(total).toBe(12_500 + 5000);
    expect(audio.appendSamplesToLiveAudioBuffer).toHaveBeenCalledWith(
      'live_acc',
      expect.any(Float32Array),
      RATE
    );
    const fractions = onProgress.mock.calls.map((c) => c[0] as number);
    expect(fractions[fractions.length - 1]).toBe(1);
    for (let i = 1; i < fractions.length; i++) {
      expect(fractions[i]!).toBeGreaterThanOrEqual(fractions[i - 1]!);
    }
  });

  it('ignores an onProgress that throws', async () => {
    const onProgress = jest.fn(() => {
      throw new Error('listener failed');
    });
    await expect(
      createOfflineAudioBufferFromRanges(
        SOURCE,
        [{ fromUs: 1_000_000, toUs: 2_000_000 }],
        { onProgress }
      )
    ).resolves.toBeDefined();
    expect(onProgress).toHaveBeenCalled();
  });

  it('inserts gapUs of silence between ranges and maps around it', async () => {
    const result = await createOfflineAudioBufferFromRanges(
      SOURCE,
      [
        { fromUs: 10_000_000, toUs: 11_000_000 },
        { fromUs: 0, toUs: 2_000_000 },
      ],
      { gapUs: 300_000 }
    );

    expect(appendedLengths()).toEqual([2000, 300, 1000]);
    const gap = audio.appendSamplesToLiveAudioBuffer!.mock
      .calls[1]![1] as Float32Array;
    expect(gap.every((v) => v === 0)).toBe(true);
    expect(result.mapping).toEqual([
      {
        sourceStartUs: 0,
        sourceEndUs: 2_000_000,
        outputStartUs: 0,
        outputEndUs: 2_000_000,
      },
      {
        sourceStartUs: 10_000_000,
        sourceEndUs: 11_000_000,
        outputStartUs: 2_300_000,
        outputEndUs: 3_300_000,
      },
    ]);
  });

  it('resamples the result when targetSampleRateHz differs and releases the intermediate', async () => {
    const result = await createOfflineAudioBufferFromRanges(
      SOURCE,
      [{ fromUs: 0, toUs: 1_000_000 }],
      { targetSampleRateHz: 16000 }
    );

    expect(audio.createOfflineAudioBufferFromOffline).toHaveBeenCalledWith(
      expect.objectContaining({ bufferId: 'off_result' }),
      { targetSampleRateHz: 16000 }
    );
    expect(audio.releasePipelineAudioBuffer).toHaveBeenCalledWith('off_result');
    expect(result.bufferId).toBe('off_resampled');
    expect(result.mapping[0]).toEqual({
      sourceStartUs: 0,
      sourceEndUs: 1_000_000,
      outputStartUs: 0,
      outputEndUs: 1_000_000,
    });
  });

  it('rejects with the cancel error on abort and releases the accumulator', async () => {
    const controller = new AbortController();
    let calls = 0;
    audio.getOfflineAudioBufferSamplesSlice!.mockImplementation(
      (_id: string, _start: number, count: number) => {
        calls += 1;
        if (calls === 2) {
          controller.abort();
        }
        return new Float32Array(count);
      }
    );

    await expect(
      createOfflineAudioBufferFromRanges(
        SOURCE,
        [{ fromUs: 0, toUs: 30_000_000 }],
        { signal: controller.signal }
      )
    ).rejects.toMatchObject({
      name: 'AbortError',
      code: 'ORCHESTRATION_CANCELLED',
    });
    expect(calls).toBe(2);
    expect(audio.releasePipelineAudioBuffer).toHaveBeenCalledWith('live_acc');
    expect(fs.unlink).not.toHaveBeenCalled(); // release deletes the SDK-owned spool
    expect(audio.finalizeLiveAudioBuffer).not.toHaveBeenCalled();
    expect(audio.transferOfflineAudioBufferFromLive).not.toHaveBeenCalled();
  });

  it('releases the accumulator when a copy step fails', async () => {
    audio.appendSamplesToLiveAudioBuffer!.mockImplementation(() => {
      throw new Error('AUDIO_BUFFER_NOT_RECORDING: not recording');
    });

    await expect(
      createOfflineAudioBufferFromRanges(SOURCE, [{ fromUs: 0, toUs: 100_000 }])
    ).rejects.toThrow('AUDIO_BUFFER_NOT_RECORDING');
    expect(audio.releasePipelineAudioBuffer).toHaveBeenCalledWith('live_acc');
    expect(fs.unlink).not.toHaveBeenCalled(); // release deletes the SDK-owned spool
  });

  it('rejects an already aborted signal before creating anything', async () => {
    const controller = new AbortController();
    controller.abort();
    await expect(
      createOfflineAudioBufferFromRanges(
        SOURCE,
        [{ fromUs: 0, toUs: 100_000 }],
        {
          signal: controller.signal,
        }
      )
    ).rejects.toMatchObject({ code: 'ORCHESTRATION_CANCELLED' });
    expect(liveCreate.createSdkSpoolLiveAudioBuffer).not.toHaveBeenCalled();
  });

  it('rejects when no range is left after normalisation', async () => {
    await expect(
      createOfflineAudioBufferFromRanges(SOURCE, [
        { fromUs: 5_000_000, toUs: 5_000_000 },
        { fromUs: 61_000_000, toUs: 70_000_000 },
      ])
    ).rejects.toThrow(/^AUDIO_INVALID_ARGUMENT: no range/);
    await expect(
      createOfflineAudioBufferFromRanges(SOURCE, [])
    ).rejects.toThrow('AUDIO_INVALID_ARGUMENT');
    expect(liveCreate.createSdkSpoolLiveAudioBuffer).not.toHaveBeenCalled();
  });

  it('rejects invalid arguments and multi-channel sources', async () => {
    await expect(
      createOfflineAudioBufferFromRanges(SOURCE, [
        { fromUs: Number.NaN, toUs: 100_000 },
      ])
    ).rejects.toThrow('AUDIO_INVALID_ARGUMENT');
    await expect(
      createOfflineAudioBufferFromRanges(
        SOURCE,
        [{ fromUs: 0, toUs: 100_000 }],
        {
          gapUs: -1000,
        }
      )
    ).rejects.toThrow('AUDIO_INVALID_ARGUMENT');

    audio.getPipelineAudioBufferInfo!.mockResolvedValueOnce({
      kind: 'offlinePcmBuffer',
      sampleRate: RATE,
      channelCount: 2,
      numSamples: SOURCE_FRAMES,
    });
    await expect(
      createOfflineAudioBufferFromRanges(SOURCE, [{ fromUs: 0, toUs: 100_000 }])
    ).rejects.toThrow(/AUDIO_INVALID_ARGUMENT: only mono/);

    audio.getPipelineAudioBufferInfo!.mockResolvedValueOnce({
      kind: 'livePcmBuffer',
      sampleRate: RATE,
      channelCount: 1,
      numSamples: SOURCE_FRAMES,
    });
    await expect(
      createOfflineAudioBufferFromRanges(SOURCE, [{ fromUs: 0, toUs: 100_000 }])
    ).rejects.toThrow('AUDIO_BUFFER_KIND_MISMATCH');
    expect(liveCreate.createSdkSpoolLiveAudioBuffer).not.toHaveBeenCalled();
  });
});
