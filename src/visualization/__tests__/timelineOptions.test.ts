jest.mock('../../NativeSherpaOnnx', () => ({
  __esModule: true,
  default: {
    computeAudioVisualizationProfile: jest.fn(),
  },
}));

import SherpaOnnx from '../../NativeSherpaOnnx';
import { computeAudioVisualizationProfile } from '../index';

const mockNative = SherpaOnnx as unknown as {
  computeAudioVisualizationProfile: jest.Mock;
};

describe('visualization timeline option resolution', () => {
  const source = { kind: 'fs', path: '/tmp/in.wav' } as const;

  beforeEach(() => {
    mockNative.computeAudioVisualizationProfile.mockReset();
    mockNative.computeAudioVisualizationProfile.mockResolvedValue({
      kind: 'spectrum_bars',
      sampleRate: 16000,
      durationUs: 1_000_000,
      barCount: 96,
      levels: Array.from({ length: 96 }, () => 0.1),
      frameCount: 0,
      frameDurationUs: 0,
    });
  });

  test('disables timeline by default', async () => {
    await computeAudioVisualizationProfile(source);

    expect(mockNative.computeAudioVisualizationProfile).toHaveBeenCalledWith(
      { kind: 'file', source },
      {
        kind: 'spectrum_bars',
        barCount: 96,
        minHz: 60,
        maxHz: 0,
        timeAggregate: 'max_hold',
        includeTimeline: false,
        maxAnalysisDurationUs: 0,
        levelsMaxStftFrames: 1024,
        analysisSampleRateHz: 0,
      }
    );
  });

  test('uses default timeline duration when includeTimeline=true', async () => {
    await computeAudioVisualizationProfile(source, { includeTimeline: true });

    expect(mockNative.computeAudioVisualizationProfile).toHaveBeenCalledWith(
      { kind: 'file', source },
      expect.objectContaining({
        includeTimeline: true,
        frameDurationUs: 500_000,
      })
    );
    expect(
      mockNative.computeAudioVisualizationProfile.mock.calls[0][1]
    ).not.toHaveProperty('frameCount');
  });

  test('frameCount has priority when both frameCount and frameDurationUs are set', async () => {
    await computeAudioVisualizationProfile(source, {
      frameCount: 24,
      frameDurationUs: 120_000,
      includeTimeline: true,
    });

    expect(mockNative.computeAudioVisualizationProfile).toHaveBeenCalledWith(
      { kind: 'file', source },
      expect.objectContaining({
        includeTimeline: true,
        frameCount: 24,
        frameDurationUs: 0,
      })
    );
  });

  test('uses frameDurationUs when provided alone', async () => {
    await computeAudioVisualizationProfile(source, {
      frameDurationUs: 250_000,
    });

    expect(mockNative.computeAudioVisualizationProfile).toHaveBeenCalledWith(
      { kind: 'file', source },
      expect.objectContaining({
        includeTimeline: true,
        frameDurationUs: 250_000,
      })
    );
  });

  test('validates frameDurationUs in µs and passes maxAnalysisDurationUs through', async () => {
    await expect(
      computeAudioVisualizationProfile(source, { frameDurationUs: 49_999 })
    ).rejects.toThrow('frameDurationUs must be between 50000 and 10000000');
    await computeAudioVisualizationProfile(source, {
      frameDurationUs: 50_000,
      maxAnalysisDurationUs: 1_000_062,
    });
    expect(
      mockNative.computeAudioVisualizationProfile
    ).toHaveBeenLastCalledWith(
      { kind: 'file', source },
      expect.objectContaining({
        frameDurationUs: 50_000,
        maxAnalysisDurationUs: 1_000_062,
      })
    );
  });

  test('rejects frameCount outside native limits', async () => {
    await expect(
      computeAudioVisualizationProfile(source, { frameCount: 7 })
    ).rejects.toThrow('AUDIO_VISUALIZATION_INVALID_OPTIONS');
  });
});
