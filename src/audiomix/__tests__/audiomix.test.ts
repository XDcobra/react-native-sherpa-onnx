jest.mock('../../imagebuffer', () => ({
  exportOfflineImageBufferFrame: jest.fn(),
  releasePipelineImageBuffer: jest.fn(),
}));

jest.mock('react-native', () => {
  const mockNative = {
    createAudioMixer: jest.fn(),
    updateAudioMixer: jest.fn(),
    renderAudioMixerToBuffer: jest.fn(),
    measureAudioMixer: jest.fn(),
    audioMixerCommand: jest.fn(),
    getAudioMixerStatus: jest.fn(),
    attachAudioMixerToPreview: jest.fn(),
    destroyAudioMixer: jest.fn(),
    getPipelineAudioBufferInfo: jest.fn(),
    releasePipelineAudioBuffer: jest.fn(),
    exportVideo: jest.fn(),
    cancelDecode: jest.fn(),
  };
  return {
    Platform: { OS: 'android' },
    NativeModules: { SherpaOnnx: {} },
    NativeEventEmitter: class {
      addListener(): { remove: () => void } {
        return { remove: () => {} };
      }
    },
    TurboModuleRegistry: { getEnforcing: () => mockNative },
    __mockNative: mockNative,
  };
});

import { createAudioMixer } from '../index';
import { encodeMixPlan } from '../wire';
import type { MixPlan } from '../types';
import { exportVideo } from '../../videobuffer';

const MUSIC = 'off_11111111-2222-3333-4444-555555555555';
const VIDEO = 'vid_off_aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee';

type MockNative = {
  createAudioMixer: jest.Mock;
  updateAudioMixer: jest.Mock;
  renderAudioMixerToBuffer: jest.Mock;
  measureAudioMixer: jest.Mock;
  audioMixerCommand: jest.Mock;
  getAudioMixerStatus: jest.Mock;
  attachAudioMixerToPreview: jest.Mock;
  destroyAudioMixer: jest.Mock;
  exportVideo: jest.Mock;
};
const rn = jest.requireMock('react-native') as { __mockNative: MockNative };
const native = rn.__mockNative;

const plan: MixPlan = {
  clips: [
    {
      id: 'music',
      source: { buffer: MUSIC },
      startUs: 0,
      gain: 0.8,
      fadeIn: { durationUs: 500_000, curve: 'equalPower' },
      muteRanges: [{ fromUs: 4_000_000, toUs: 4_500_000 }],
    },
    {
      id: 'voice',
      source: { file: { kind: 'fs', path: '/tmp/voice.wav' } },
      startUs: 1_000_000,
      sourceInUs: 250_000,
      sourceOutUs: 2_250_000,
      pan: 0.5,
      gainPoints: [
        { timeUs: 0, gain: 1 },
        { timeUs: 1_000_000, gain: 0.5 },
      ],
    },
    { id: 'track', source: { video: VIDEO }, startUs: 3_250_000.4 },
  ],
  ducking: [{ targets: ['music'], triggers: ['voice'], amountDb: -9 }],
  crossfades: [{ from: 'voice', to: 'track', durationUs: 200_000 }],
};

beforeEach(() => {
  for (const m of Object.values(native)) m.mockReset();
  native.createAudioMixer.mockResolvedValue({
    mixerId: 'mix_1',
    sampleRate: 48000,
    channels: 2,
    durationUs: 6_000_000,
    crossfades: [{ from: 1, to: 2, startUs: 3_150_000, endUs: 3_350_000 }],
  });
  native.audioMixerCommand.mockResolvedValue({
    state: 'playing',
    underruns: 0,
  });
  native.destroyAudioMixer.mockResolvedValue(undefined);
});

describe('encodeMixPlan', () => {
  it('lays the plan out in the documented wire order', () => {
    const w = encodeMixPlan(plan);
    expect(w.numbers.slice(0, 7)).toEqual([1, 48000, 2, -1, 3, 1, 1]);
    expect(w.strings).toEqual([
      'music',
      'voice',
      'track',
      MUSIC,
      'file:{"kind":"fs","path":"/tmp/voice.wav"}',
      VIDEO,
    ]);
    expect(w.files).toEqual([{ kind: 'fs', path: '/tmp/voice.wav' }]);
    expect(w.fileStringIndices).toEqual([4]);
    // music: buffer, string 3, track 0, in 0, out -1, start 0, gain, pan,
    // fade in 500 ms equalPower, no fade out, speed 1, keepPitch, 0 points, 1 mute.
    expect(w.numbers.slice(7, 23)).toEqual([
      0, 3, 0, 0, -1, 0, 0.8, 0, 500_000, 1, 0, 0, 1, 1, 0, 1,
    ]);
    expect(w.numbers.slice(23, 25)).toEqual([4_000_000, 4_500_000]);
    // voice: file at string 4 with two gain points.
    expect(w.numbers.slice(25, 41)).toEqual([
      1, 4, 0, 250_000, 2_250_000, 1_000_000, 1, 0.5, 0, 0, 0, 0, 1, 1, 2, 0,
    ]);
    expect(w.numbers.slice(41, 45)).toEqual([0, 1, 1_000_000, 0.5]);
    // track: video, start rounded to whole µs.
    expect(w.numbers.slice(45, 51)).toEqual([2, 5, 0, 0, -1, 3_250_000]);
    // ducking: 1 target, 1 trigger, -9 dB, default attack / release, music, voice.
    expect(w.numbers.slice(61, 68)).toEqual([1, 1, -9, 50_000, 300_000, 0, 1]);
    // crossfade voice -> track, 200 ms, equal power.
    expect(w.numbers.slice(68)).toEqual([1, 2, 200_000, 1]);
  });

  it('sends a file once and keys it on the source, whatever its key order', () => {
    const w = encodeMixPlan({
      clips: [
        {
          id: 'a',
          source: { file: { kind: 'fs', path: '/x.wav' } },
          startUs: 0,
        },
        {
          id: 'b',
          source: { file: { path: '/x.wav', kind: 'fs' } as never },
          startUs: 1,
        },
        {
          id: 'c',
          source: { file: { kind: 'fs', path: '/y.wav' } },
          startUs: 2,
        },
      ],
    });
    expect(w.files).toHaveLength(2);
    expect(w.fileStringIndices).toEqual([3, 4]);
    // Clips a and b share string 3.
    expect(w.numbers[7 + 1]).toBe(3);
    expect(w.numbers[23 + 1]).toBe(3);
    expect(w.numbers[39 + 1]).toBe(4);
  });

  it('rejects malformed plans with AUDIO_MIX_INVALID_PLAN', () => {
    const bad = (p: unknown) => () => encodeMixPlan(p as MixPlan);
    expect(bad({})).toThrow('AUDIO_MIX_INVALID_PLAN');
    expect(bad({ clips: [{ id: 'a', source: {}, startUs: 0 }] })).toThrow(
      'needs file, buffer or video'
    );
    expect(
      bad({
        clips: [
          { id: 'a', source: { buffer: MUSIC }, startUs: 0 },
          { id: 'a', source: { buffer: MUSIC }, startUs: 0 },
        ],
      })
    ).toThrow('used twice');
    expect(
      bad({
        clips: [{ id: 'a', source: { buffer: MUSIC }, startUs: 0, pan: 2 }],
      })
    ).toThrow('pan must be -1..1');
    expect(
      bad({
        clips: [{ id: 'a', source: { buffer: MUSIC }, startUs: 0 }],
        crossfades: [{ from: 'a', to: 'b', durationUs: 10 }],
      })
    ).toThrow("no clip 'b'");
    expect(
      bad({
        clips: [{ id: 'a', source: { buffer: MUSIC }, startUs: 0 }],
        ducking: [{ targets: ['a'], triggers: ['a'] }],
      })
    ).toThrow('cannot duck itself');
    expect(
      bad({ clips: [{ id: 'a', source: { buffer: 'live_x' }, startUs: 0 }] })
    ).toThrow();
    expect(bad({ clips: [], channels: 3 })).toThrow('channels must be 1 or 2');
  });

  it('encodes speed and keepPitch', () => {
    const w = encodeMixPlan({
      clips: [
        {
          id: 'a',
          source: { buffer: MUSIC },
          startUs: 0,
          speed: 0.5,
          keepPitch: false,
        },
      ],
    });
    expect(w.numbers[7 + 12]).toBe(0.5);
    expect(w.numbers[7 + 13]).toBe(0);
    const d = encodeMixPlan({
      clips: [{ id: 'a', source: { buffer: MUSIC }, startUs: 0 }],
    });
    expect(d.numbers[7 + 12]).toBe(1);
    expect(d.numbers[7 + 13]).toBe(1);
  });

  it('rejects a speed outside 0.25..4', () => {
    for (const speed of [0.2, 4.5, 0, -1, NaN, Infinity]) {
      expect(() =>
        encodeMixPlan({
          clips: [{ id: 'a', source: { buffer: MUSIC }, startUs: 0, speed }],
        })
      ).toThrow('speed must be 0.25..4');
    }
    expect(() =>
      encodeMixPlan({
        clips: [
          { id: 'a', source: { buffer: MUSIC }, startUs: 0, speed: 0.25 },
          { id: 'b', source: { buffer: MUSIC }, startUs: 0, speed: 4 },
        ],
      })
    ).not.toThrow();
  });
});

describe('createAudioMixer', () => {
  it('sends the wire plan and maps crossfades back to ids', async () => {
    const mixer = await createAudioMixer(plan);
    expect(native.createAudioMixer).toHaveBeenCalledWith(encodeMixPlan(plan));
    expect(mixer.mixerId).toBe('mix_1');
    expect(mixer.channels).toBe(2);
    expect(mixer.info.crossfades).toEqual([
      { from: 'voice', to: 'track', startUs: 3_150_000, endUs: 3_350_000 },
    ]);
  });

  it('drives playback and measures natively', async () => {
    const mixer = await createAudioMixer(plan);
    await mixer.play();
    await mixer.seekTo(1_500_000.6);
    expect(native.audioMixerCommand).toHaveBeenCalledWith('mix_1', 'play', 0);
    expect(native.audioMixerCommand).toHaveBeenCalledWith(
      'mix_1',
      'seek',
      1_500_001
    );
    native.measureAudioMixer.mockResolvedValue({
      levels: [[0.5, 0.25, 0.35, 0.17]],
    });
    const levels = await mixer.measureLevels([{ fromUs: 0, toUs: 1_000_000 }]);
    expect(native.measureAudioMixer).toHaveBeenCalledWith(
      'mix_1',
      [0, 1_000_000]
    );
    expect(levels[0]).toEqual({
      fromUs: 0,
      toUs: 1_000_000,
      peak: [0.5, 0.25],
      rms: [0.35, 0.17],
    });
    expect(() => mixer.setVolume(2)).toThrow('volume must be 0..1');
  });

  it('refuses calls after release', async () => {
    const mixer = await createAudioMixer(plan);
    await mixer.destroy();
    await mixer.destroy();
    expect(native.destroyAudioMixer).toHaveBeenCalledTimes(1);
    await expect(mixer.play()).rejects.toThrow('AUDIO_MIX_NOT_FOUND');
  });
});

describe('exportVideo audio: { mix }', () => {
  const dest = { kind: 'fs' as const, path: '/tmp/out.mp4' };
  beforeEach(() => {
    native.exportVideo.mockResolvedValue({
      outputKind: 'fs',
      outputPath: '/tmp/out.mp4',
    });
  });

  it('prepares a mixer for a plan, exports with it and releases it', async () => {
    await exportVideo(VIDEO, dest, 'mp4', { audio: { mix: plan } });
    const opts = native.exportVideo.mock.calls[0][3];
    expect(opts.audioSource).toBe('mix');
    expect(opts.audioMixerId).toBe('mix_1');
    expect(native.destroyAudioMixer).toHaveBeenCalledWith('mix_1');
  });

  it('uses a mixer passed in and leaves it alive', async () => {
    const mixer = await createAudioMixer(plan);
    native.createAudioMixer.mockClear();
    await exportVideo(VIDEO, dest, 'mp4', {
      audio: { source: 'mix', mix: mixer },
    });
    expect(native.createAudioMixer).not.toHaveBeenCalled();
    expect(native.exportVideo.mock.calls[0][3].audioMixerId).toBe('mix_1');
    expect(native.destroyAudioMixer).not.toHaveBeenCalled();
  });

  it('releases the temporary mixer when the export fails', async () => {
    native.exportVideo.mockRejectedValue(
      new Error('VIDEO_ENCODE_FAILED: boom')
    );
    await expect(
      exportVideo(VIDEO, dest, 'mp4', { audio: { mix: plan } })
    ).rejects.toThrow('VIDEO_ENCODE_FAILED');
    expect(native.destroyAudioMixer).toHaveBeenCalledWith('mix_1');
  });
});
