import type { FileSource } from 'react-native-sherpa-onnx/fileio';
import type { MixClip, MixPlan } from 'react-native-sherpa-onnx/audiomix';
import type { OfflineVideoBufferRef } from 'react-native-sherpa-onnx/videobuffer';

/** Bundled sources of the Audio mix screen (see assets/test_videos/README.md, "Audio mix"). */
export interface MixSources {
  /** 12 s stereo 44.1 kHz synthetic music bed. */
  music: FileSource;
  /** 16 s two-speaker English speech, mono 16 kHz. */
  speech: FileSource;
  /** Mono 16 kHz English voice. */
  voice: FileSource;
  /** 8 s H.264 + AAC stereo clip (its track as a source, and the preview). */
  video: OfflineVideoBufferRef;
}

/** A region the screen measures after building the plan. */
export interface MixRegion {
  label: string;
  fromUs: number;
  toUs: number;
}

export interface MixPreset {
  id: string;
  title: string;
  description: string;
  build: (s: MixSources, knob: number) => MixPlan;
  regions: MixRegion[];
  /** What the live control changes (applied with updatePlan while playing). */
  knob: { label: string; values: number[]; initial: number };
}

const S = 1_000_000;

export const PRESETS: MixPreset[] = [
  {
    id: 'duck',
    title: 'Duck music under speech',
    description:
      'Stereo music bed, two-speaker speech from 2 s to 10 s ducks it (attack 80 ms, release 400 ms).',
    build: (s, amountDb) => ({
      clips: [
        {
          id: 'music',
          source: { file: s.music },
          startUs: 0,
          sourceOutUs: 12 * S,
        },
        {
          id: 'speech',
          source: { file: s.speech },
          startUs: 2 * S,
          sourceOutUs: 8 * S,
          gain: 1.4,
        },
      ],
      ducking: [
        {
          targets: ['music'],
          triggers: ['speech'],
          amountDb,
          attackUs: 80_000,
          releaseUs: 400_000,
        },
      ],
    }),
    regions: [
      { label: 'music alone', fromUs: 0.5 * S, toUs: 1.9 * S },
      { label: 'ducked + speech', fromUs: 2.2 * S, toUs: 9.8 * S },
      { label: 'released', fromUs: 10.5 * S, toUs: 11.9 * S },
    ],
    knob: { label: 'duck dB', values: [-6, -12, -24], initial: -12 },
  },
  {
    id: 'crossfade',
    title: 'Crossfade seam',
    description:
      'Music [0, 4) s then music [6, 10) s at 4 s, with an equal-power crossfade at the seam.',
    build: (s, ms) => ({
      clips: [
        {
          id: 'a',
          source: { file: s.music },
          startUs: 0,
          sourceInUs: 0,
          sourceOutUs: 4 * S,
        },
        {
          id: 'b',
          source: { file: s.music },
          startUs: 4 * S,
          sourceInUs: 6 * S,
          sourceOutUs: 10 * S,
        },
      ],
      crossfades: [
        { from: 'a', to: 'b', durationUs: ms * 1000, curve: 'equalPower' },
      ],
    }),
    regions: [
      { label: 'clip a', fromUs: 1 * S, toUs: 3 * S },
      { label: 'seam ±0.5 s', fromUs: 3.5 * S, toUs: 4.5 * S },
      { label: 'clip b', fromUs: 5 * S, toUs: 7 * S },
    ],
    knob: { label: 'crossfade ms', values: [100, 500, 1000], initial: 500 },
  },
  {
    id: 'mute',
    title: 'Mute a range',
    description: 'Music 0–8 s with [3, 5) s muted (5 ms ramps at the edges).',
    build: (s, gain) => ({
      clips: [
        {
          id: 'music',
          source: { file: s.music },
          startUs: 0,
          sourceOutUs: 8 * S,
          gain,
          muteRanges: [{ fromUs: 3 * S, toUs: 5 * S }],
        },
      ],
    }),
    regions: [
      { label: 'before', fromUs: 1 * S, toUs: 2.9 * S },
      { label: 'muted', fromUs: 3.01 * S, toUs: 4.99 * S },
      { label: 'after', fromUs: 5.1 * S, toUs: 7 * S },
    ],
    knob: { label: 'music gain', values: [0.5, 1, 1.5], initial: 1 },
  },
  {
    id: 'monoStereo',
    title: 'Mono voice + stereo music',
    description:
      'Mono 16 kHz voice centred (−3 dB per channel) over the stereo music at 0.4, fades on the music, the video clip’s own track at 8 s.',
    build: (s, pan) => ({
      clips: [
        {
          id: 'music',
          source: { file: s.music },
          startUs: 0,
          sourceOutUs: 12 * S,
          gain: 0.4,
          fadeIn: { durationUs: 1 * S, curve: 'equalPower' },
          fadeOut: { durationUs: 2 * S, curve: 'sCurve' },
        },
        { id: 'voice', source: { file: s.voice }, startUs: 1 * S, pan },
        {
          id: 'track',
          source: { video: s.video },
          startUs: 12 * S,
          sourceInUs: 1 * S,
          sourceOutUs: 4 * S,
          gainPoints: [
            { timeUs: 0, gain: 0.2 },
            { timeUs: 3 * S, gain: 1 },
          ],
        },
      ],
    }),
    regions: [
      { label: 'music fade-in', fromUs: 0, toUs: 0.9 * S },
      { label: 'voice + music', fromUs: 1.5 * S, toUs: 4 * S },
      { label: 'video track', fromUs: 12.2 * S, toUs: 14.8 * S },
    ],
    knob: { label: 'voice pan', values: [-1, 0, 1], initial: 0 },
  },
  {
    id: 'halfSpeed',
    title: 'Half speed, keep pitch',
    description:
      'Two-speaker speech [2, 10) s at 0.5× from 1 s (it covers 16 s), over the music bed at 0.4. The pitch stays; the live control changes the speed while playing.',
    build: (s, speed) => ({
      clips: [
        {
          id: 'music',
          source: { file: s.music },
          startUs: 0,
          sourceOutUs: 12 * S,
          gain: 0.4,
        },
        {
          id: 'speech',
          source: { file: s.speech },
          startUs: 1 * S,
          sourceInUs: 2 * S,
          sourceOutUs: 10 * S,
          speed,
          keepPitch: true,
        },
      ],
    }),
    regions: [
      { label: 'music alone', fromUs: 0.2 * S, toUs: 0.9 * S },
      { label: 'speech + music', fromUs: 2 * S, toUs: 8 * S },
    ],
    knob: { label: 'speed', values: [0.5, 0.75, 1, 1.5], initial: 0.5 },
  },
  {
    id: 'doubleSpeed',
    title: 'Double speed, no pitch keep',
    description:
      'The same speech at 2× with keepPitch false: it is resampled, so the voice is an octave higher and it covers 4 s. The live control changes the speed while playing.',
    build: (s, speed) => ({
      clips: [
        {
          id: 'speech',
          source: { file: s.speech },
          startUs: 1 * S,
          sourceInUs: 2 * S,
          sourceOutUs: 10 * S,
          speed,
          keepPitch: false,
        },
      ],
    }),
    regions: [{ label: 'speech', fromUs: 1.2 * S, toUs: 4.8 * S }],
    knob: { label: 'speed', values: [1.25, 1.5, 2, 3], initial: 2 },
  },
];

const LANE_SPEEDS = [0.5, 0.75, 1.25, 1.5, 0.6, 0.9, 1.1, 1.8];

/**
 * A load test: `count` clips of the music staggered by 1.5 s over 10 minutes,
 * each with a fade, a pan, automation and a mute, the speech ducking the rest.
 * `stretched`: each lane plays its music clips at its own speed (0.5×–1.8×)
 * with the pitch kept, so every lane is a distinct time-stretch.
 */
export function loadPlan(
  s: MixSources,
  count: number,
  stretched = false
): MixPlan {
  const clips: MixClip[] = [];
  const total = 600 * S;
  for (let i = 0; i < count; ++i) {
    const per = Math.floor(total / 10 / S) * S;
    for (let k = 0; k < 10; ++k) {
      const startUs = k * per + i * 1.5 * S;
      if (startUs >= total) break;
      clips.push({
        id: `m${i}_${k}`,
        source: { file: s.music },
        startUs,
        sourceOutUs: 12 * S,
        ...(stretched
          ? { speed: LANE_SPEEDS[i % LANE_SPEEDS.length]!, keepPitch: true }
          : {}),
        gain: 0.8 / count,
        pan: (i % 3) - 1,
        fadeIn: { durationUs: 0.5 * S, curve: 'equalPower' },
        fadeOut: { durationUs: 1 * S },
        gainPoints: [
          { timeUs: 0, gain: 1 },
          { timeUs: (stretched ? 4 : 6) * S, gain: 0.5 },
        ],
        muteRanges: [
          stretched
            ? { fromUs: 5 * S, toUs: 5.5 * S }
            : { fromUs: 8 * S, toUs: 8.5 * S },
        ],
      });
    }
  }
  clips.push({
    id: 'speech',
    source: { file: s.speech },
    startUs: 30 * S,
    sourceOutUs: 16 * S,
  });
  return {
    clips,
    durationUs: total,
    ducking: [
      {
        targets: clips.filter((c) => c.id !== 'speech').map((c) => c.id),
        triggers: ['speech'],
        amountDb: -10,
      },
    ],
  };
}
