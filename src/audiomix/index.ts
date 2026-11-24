/**
 * Native audio mixer (E21) — public API for react-native-sherpa-onnx/audiomix.
 *
 * JavaScript sends a mix plan and gets small values back; the sources and
 * the mixed audio stay in native memory.
 */
import { TurboModuleRegistry } from 'react-native';
import type { Spec } from '../NativeSherpaOnnx';
import {
  getPipelineAudioBufferInfo,
  releasePipelineAudioBuffer,
} from '../audiobuffer';
import type {
  OfflineAudioBufferInfo,
  OfflineAudioBufferRef,
  OfflineBufferHandle,
} from '../audiobuffer/types';
import { saveAudioAsFile } from '../audio';
import type {
  AudioMixer,
  AudioMixerInfo,
  AudioMixerStatus,
  MixLevels,
  MixPlan,
} from './types';
import { encodeMixPlan } from './wire';

const getNative = (): Spec =>
  TurboModuleRegistry.getEnforcing<Spec>('SherpaOnnx');

function parseInfo(
  raw: Record<string, unknown>,
  plan: MixPlan
): AudioMixerInfo {
  const ids = plan.clips.map((c) => c.id);
  const xf = Array.isArray(raw.crossfades)
    ? (raw.crossfades as Record<string, number>[])
    : [];
  return {
    mixerId: String(raw.mixerId ?? ''),
    sampleRate: Number(raw.sampleRate ?? 0),
    channels: Number(raw.channels ?? 2) === 1 ? 1 : 2,
    durationUs: Number(raw.durationUs ?? 0),
    crossfades: xf.map((x) => ({
      from: ids[Number(x.from)] ?? String(x.from),
      to: ids[Number(x.to)] ?? String(x.to),
      startUs: Number(x.startUs ?? 0),
      endUs: Number(x.endUs ?? 0),
    })),
  };
}

function parseStatus(raw: Record<string, unknown>): AudioMixerStatus {
  const status: AudioMixerStatus = {
    state: (raw.state as AudioMixerStatus['state']) ?? 'idle',
    positionUs: Number(raw.positionUs ?? 0),
    durationUs: Number(raw.durationUs ?? 0),
    sampleRate: Number(raw.sampleRate ?? 0),
    channels: Number(raw.channels ?? 2) === 1 ? 1 : 2,
    clips: Number(raw.clips ?? 0),
    underruns: Number(raw.underruns ?? 0),
    outputUnderruns: Number(raw.outputUnderruns ?? -1),
    aheadMs: Number(raw.aheadMs ?? 0),
    renderMsMean: Number(raw.renderMsMean ?? 0),
    renderMsMax: Number(raw.renderMsMax ?? 0),
    planSwaps: Number(raw.planSwaps ?? 0),
    ramBytes: Number(raw.ramBytes ?? 0),
    mappedBytes: Number(raw.mappedBytes ?? 0),
  };
  if (typeof raw.previewId === 'string') status.previewId = raw.previewId;
  return status;
}

function checkUs(v: number | undefined, what: string): number | undefined {
  if (v === undefined) return undefined;
  if (typeof v !== 'number' || !Number.isFinite(v) || v < 0) {
    throw Object.assign(
      new Error(`AUDIO_MIX_INVALID_PLAN: ${what} must be a finite number >= 0`),
      { code: 'AUDIO_MIX_INVALID_PLAN' }
    );
  }
  return Math.round(v);
}

/**
 * Prepares a mix plan natively and returns a mixer for live playback, plan
 * updates while playing, offline renders and the export.
 * @throws {Error} `AUDIO_MIX_INVALID_PLAN` — malformed plan (unknown ids, bad ranges, crossfade clips that do not meet).
 * @throws {Error} `AUDIO_MIX_UNSUPPORTED` — `speed` other than 1 or `keepPitch: false` (time-stretch is not built yet).
 * @throws {Error} `AUDIO_MIX_SOURCE_FAILED` — a source cannot be read or decoded (missing file, video without audio).
 */
export async function createAudioMixer(plan: MixPlan): Promise<AudioMixer> {
  const native = getNative();
  const raw = (await native.createAudioMixer(
    encodeMixPlan(plan) as unknown as Object
  )) as Record<string, unknown>;
  let info = parseInfo(raw, plan);
  const mixerId = info.mixerId;
  let released = false;
  const live = () => {
    if (released) {
      throw Object.assign(
        new Error('AUDIO_MIX_NOT_FOUND: mixer was released'),
        {
          code: 'AUDIO_MIX_NOT_FOUND',
        }
      );
    }
  };
  const command = async (cmd: string, arg = 0) => {
    live();
    return parseStatus(
      (await native.audioMixerCommand(mixerId, cmd, arg)) as Record<
        string,
        unknown
      >
    );
  };
  const renderToBuffer = async (options?: {
    fromUs?: number;
    toUs?: number;
  }) => {
    live();
    const from = checkUs(options?.fromUs, 'fromUs') ?? 0;
    const to = checkUs(options?.toUs, 'toUs') ?? -1;
    const r = (await native.renderAudioMixerToBuffer(mixerId, from, to)) as {
      bufferId: string;
    };
    const bufferInfo = (await getPipelineAudioBufferInfo(
      r.bufferId as OfflineBufferHandle
    )) as unknown as OfflineAudioBufferInfo;
    const ref: OfflineAudioBufferRef = {
      info: bufferInfo,
      bufferId: r.bufferId as OfflineBufferHandle,
    };
    return ref;
  };
  const mixer: AudioMixer = {
    mixerId,
    sampleRate: info.sampleRate,
    channels: info.channels,
    get info() {
      return info;
    },
    async updatePlan(next: MixPlan) {
      live();
      const r = (await native.updateAudioMixer(
        mixerId,
        encodeMixPlan(next) as unknown as Object
      )) as Record<string, unknown>;
      info = parseInfo(r, next);
      return info;
    },
    renderToBuffer,
    async renderToFile(destination, format, options) {
      const { fromUs, toUs, ...save } = options ?? {};
      const buffer = await renderToBuffer({ fromUs, toUs });
      try {
        return await saveAudioAsFile(buffer, destination, format, save);
      } finally {
        await releasePipelineAudioBuffer(buffer.bufferId);
      }
    },
    async measureLevels(ranges) {
      live();
      if (!Array.isArray(ranges)) {
        throw Object.assign(
          new Error('AUDIO_MIX_INVALID_PLAN: ranges must be an array'),
          {
            code: 'AUDIO_MIX_INVALID_PLAN',
          }
        );
      }
      const flat: number[] = [];
      for (const r of ranges) {
        const a = checkUs(r?.fromUs, 'fromUs') ?? 0;
        const b = checkUs(r?.toUs, 'toUs') ?? 0;
        flat.push(a, b);
      }
      const reply = (await native.measureAudioMixer(mixerId, flat)) as {
        levels?: number[][];
      };
      const levels = reply.levels ?? [];
      return ranges.map((r, i): MixLevels => {
        const l = levels[i] ?? [0, 0, 0, 0];
        return {
          fromUs: r.fromUs,
          toUs: r.toUs,
          peak: [l[0] ?? 0, l[1] ?? 0],
          rms: [l[2] ?? 0, l[3] ?? 0],
        };
      });
    },
    play: () => command('play'),
    pause: () => command('pause'),
    seekTo: (positionUs: number) =>
      command('seek', checkUs(positionUs, 'positionUs') ?? 0),
    setVolume: (volume: number) => {
      if (
        typeof volume !== 'number' ||
        !Number.isFinite(volume) ||
        volume < 0 ||
        volume > 1
      ) {
        throw Object.assign(
          new Error('AUDIO_MIX_INVALID_PLAN: volume must be 0..1'),
          {
            code: 'AUDIO_MIX_INVALID_PLAN',
          }
        );
      }
      return command('volume', volume);
    },
    async getStatus() {
      live();
      return parseStatus(
        (await native.getAudioMixerStatus(mixerId)) as Record<string, unknown>
      );
    },
    async attachToPreview(player) {
      live();
      return parseStatus(
        (await native.attachAudioMixerToPreview(
          mixerId,
          player ? String(player.playerId) : ''
        )) as Record<string, unknown>
      );
    },
    async release() {
      if (released) return;
      released = true;
      await native.releaseAudioMixer(mixerId);
    },
  };
  return mixer;
}

export { encodeMixPlan } from './wire';
export type { MixPlanWire } from './wire';
export type {
  AudioMixer,
  AudioMixerInfo,
  AudioMixerStatus,
  MixClip,
  MixClipSource,
  MixCrossfade,
  MixCrossfadeInfo,
  MixDucking,
  MixFade,
  MixFadeCurve,
  MixGainPoint,
  MixLevels,
  MixMuteRange,
  MixPlan,
} from './types';
