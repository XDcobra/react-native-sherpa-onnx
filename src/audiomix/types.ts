import type { FileDestination, FileSource } from '../fileio/types';
import type { OfflineAudioBufferIdSource } from '../audiobuffer/types';
import type { OfflineVideoBufferIdSource } from '../videobuffer/types';

/**
 * Gain curve of a fade, `t` from 0 (silent) to 1 (full):
 * - `linear`: `t`
 * - `equalPower`: `sin(t·π/2)` (constant power against its mirror)
 * - `sCurve`: `t²(3 − 2t)`
 * - `exponential`: linear in dB from −60 dB to 0 dB (exactly 0 at `t = 0`)
 */
export type MixFadeCurve = 'linear' | 'equalPower' | 'sCurve' | 'exponential';

export interface MixFade {
  /** Length of the fade (µs, > 0). */
  durationUs: number;
  /** Default `linear`. */
  curve?: MixFadeCurve;
}

/**
 * Where a clip's sound comes from. Sources at another sample rate are
 * resampled once (band-limited) when the plan is prepared; everything stays
 * in native memory.
 * - `file`: an audio file (any format the SDK's FFmpeg decodes).
 * - `buffer`: an offline AudioBuffer, mono or stereo (read in place at the mix rate).
 * - `video`: the audio track of an offline VideoBuffer (`track` 0, the only one);
 *   only the ranges the plan uses are decoded.
 */
export type MixClipSource =
  | { file: FileSource }
  | { buffer: OfflineAudioBufferIdSource }
  | { video: OfflineVideoBufferIdSource; track?: 0 };

/** A gain value at a clip-local time (µs after the clip's `startUs`). */
export interface MixGainPoint {
  timeUs: number;
  /** Linear gain, 0..16. */
  gain: number;
}

/** A clip-local range `[fromUs, toUs)` that is silent (5 ms ramps outside its edges). */
export interface MixMuteRange {
  fromUs: number;
  toUs: number;
}

/**
 * One clip on the mix timeline: `[sourceInUs, sourceOutUs)` of its source,
 * starting at `startUs`.
 */
export interface MixClip {
  /** Unique in the plan; ducking and crossfades refer to it. */
  id: string;
  source: MixClipSource;
  /** Default 0. */
  sourceInUs?: number;
  /** Default: the end of the source. */
  sourceOutUs?: number;
  startUs: number;
  /** Linear gain 0..16. Default 1. */
  gain?: number;
  fadeIn?: MixFade;
  fadeOut?: MixFade;
  /** Gain automation, interpolated linearly; the first and last values hold. */
  gainPoints?: MixGainPoint[];
  muteRanges?: MixMuteRange[];
  /**
   * −1 (left) … 1 (right), default 0. A mono clip on a stereo mix uses the
   * −3 dB pan law (centre: each channel at −3 dB); a stereo clip is balanced
   * (centre: unchanged).
   */
  pan?: number;
  /**
   * Playback speed, 0.25–4, default 1. The clip covers
   * `(sourceOutUs − sourceInUs) / speed` of the timeline, sample-exact at its
   * `startUs`. Fades, `gainPoints`, `muteRanges`, ducking and crossfades are on
   * the timeline, not the source. A crossfade handle is `duration · speed` of
   * source.
   */
  speed?: number;
  /**
   * With a `speed` other than 1: `true` (default) time-stretches, so the pitch
   * stays; `false` resamples, so the pitch moves with the speed (2× is one
   * octave up). No effect at speed 1.
   */
  keepPitch?: boolean;
}

/**
 * Lowers the `targets` by `amountDb` while any of the `triggers` plays (its
 * range on the timeline). The gain moves linearly in dB: down over
 * `attackUs`, back up over `releaseUs`.
 */
export interface MixDucking {
  targets: string[];
  triggers: string[];
  /** −120..0, default −12. */
  amountDb?: number;
  /** µs, 0..60 000 000. Default 50 000. */
  attackUs?: number;
  /** µs, 0..60 000 000. Default 300 000. */
  releaseUs?: number;
}

/**
 * A crossfade where clip `from` ends and clip `to` starts (they must meet).
 * It is centred on the seam and uses the material past `from`'s out and
 * before `to`'s in; where there is less, it is shortened to what is there
 * (`AudioMixerInfo.crossfades` gives the applied range).
 */
export interface MixCrossfade {
  from: string;
  to: string;
  durationUs: number;
  /** `equalPower` (default, constant power) or `linear` (constant gain). */
  curve?: 'equalPower' | 'linear';
}

export interface MixPlan {
  clips: MixClip[];
  ducking?: MixDucking[];
  crossfades?: MixCrossfade[];
  /** 1 or 2 (default 2). Fixed for a mixer. */
  channels?: 1 | 2;
  /** Mix rate, 8000..192000 (default 48000). Fixed for a mixer. */
  sampleRate?: number;
  /** Length of the mix; default: where the last clip ends. */
  durationUs?: number;
}

/** A crossfade as applied (µs on the mix timeline). */
export interface MixCrossfadeInfo {
  from: string;
  to: string;
  startUs: number;
  endUs: number;
}

export interface AudioMixerInfo {
  mixerId: string;
  sampleRate: number;
  channels: 1 | 2;
  durationUs: number;
  crossfades: MixCrossfadeInfo[];
}

/** Readouts of a mixer and its live output. */
export interface AudioMixerStatus {
  /** `idle` (no output yet), `paused`, `playing` or `ended`. */
  state: 'idle' | 'paused' | 'playing' | 'ended';
  positionUs: number;
  durationUs: number;
  sampleRate: number;
  channels: 1 | 2;
  clips: number;
  /** Times the output ran dry while playing (the mix was late). */
  underruns: number;
  /** Underruns the platform reported itself (Android AudioTrack); -1 when unknown. */
  outputUnderruns: number;
  /** Audio queued ahead of the playhead (ms). */
  aheadMs: number;
  /** Time to render one 10 ms block (ms). */
  renderMsMean: number;
  renderMsMax: number;
  /** Plans the playhead has taken over (including the first). */
  planSwaps: number;
  /** Native memory of the sources: RAM and memory-mapped spool files. */
  ramBytes: number;
  mappedBytes: number;
  /** The video preview that plays this mixer, if any. */
  previewPlayerId?: string;
}

/** Peak and RMS (linear) per channel of a range; a mono mix repeats its channel. */
export interface MixLevels {
  fromUs: number;
  toUs: number;
  peak: [number, number];
  rms: [number, number];
}

export interface AudioMixer {
  readonly mixerId: string;
  readonly sampleRate: number;
  readonly channels: 1 | 2;
  /** Info of the plan in use (updated by `updatePlan`). */
  readonly info: AudioMixerInfo;
  /**
   * Replaces the plan; a playing mix takes it at the next block, crossfaded
   * over 10 ms (no restart). Sources the plans share are kept.
   * @throws {Error} `AUDIO_MIX_INVALID_PLAN` — malformed plan, or a changed `sampleRate` / `channels`.
   * @throws {Error} `AUDIO_MIX_SOURCE_FAILED` — a source cannot be read or decoded.
   */
  updatePlan(plan: MixPlan): Promise<AudioMixerInfo>;
  /** Renders `[fromUs, toUs)` (default: all) into a new offline AudioBuffer (interleaved when stereo). */
  renderToBuffer(options?: {
    fromUs?: number;
    toUs?: number;
  }): Promise<import('../audiobuffer/types').OfflineAudioBufferRef>;
  /** Renders the mix and encodes it with `saveAudioAsFile` (wav, flac, mp3, …). */
  renderToFile(
    destination: FileDestination,
    format: import('../audio/types').AudioOutputFormat,
    options?: {
      fromUs?: number;
      toUs?: number;
    } & Omit<import('../audio/types').SaveAudioOptions, 'ranges'>
  ): Promise<import('../fileio/types').ResolvedFileRef>;
  /** Peak / RMS per channel of each range, computed natively. */
  measureLevels(
    ranges: Array<{ fromUs: number; toUs: number }>
  ): Promise<MixLevels[]>;
  /**
   * Plays the mix through the device output (created on first play). Resolves
   * without an error and changes nothing when the mix already plays.
   */
  play(): Promise<AudioMixerStatus>;
  /**
   * Pauses the live output. Resolves without an error and changes nothing when
   * the mix is not playing (before the first play, paused or ended).
   */
  pause(): Promise<AudioMixerStatus>;
  seekTo(positionUs: number): Promise<AudioMixerStatus>;
  setVolume(volume: number): Promise<AudioMixerStatus>;
  getStatus(): Promise<AudioMixerStatus>;
  /**
   * Makes the mix the sound of a video preview instead of the clip's track
   * (the preview's position is the mix position; its own output stops).
   * `null` gives the preview its track back.
   * @throws {Error} `VIDEO_PREVIEW_AUDIO_UNSUPPORTED` — the preview's clip has no playable audio track.
   */
  attachToPreview(
    player: import('../videopreview/types').VideoPreviewPlayer | null
  ): Promise<AudioMixerStatus>;
  /** Stops playback and frees the native mixer and its sources. Idempotent. */
  destroy(): Promise<void>;
}

/** Error codes of the audio mix API. */
export const AudioMixErrorCode = {
  INVALID_PLAN: 'AUDIO_MIX_INVALID_PLAN',
  NOT_FOUND: 'AUDIO_MIX_NOT_FOUND',
  OUTPUT_FAILED: 'AUDIO_MIX_OUTPUT_FAILED',
  SOURCE_FAILED: 'AUDIO_MIX_SOURCE_FAILED',
} as const;

export type AudioMixErrorCode =
  (typeof AudioMixErrorCode)[keyof typeof AudioMixErrorCode];
