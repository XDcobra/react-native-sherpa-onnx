/**
 * The bridge form of a MixPlan: flat numbers and strings (no JSON), read by
 * `DecodeMixPlanWire` in android/src/main/cpp/video/mix/MixPlan.cpp.
 *
 * numbers: [version=1, sampleRate, channels, durationUs (-1 auto),
 *           clipCount, duckCount, crossfadeCount,
 *           per clip: kind (0 buffer, 1 file, 2 video), stringIndex, track,
 *             sourceInUs, sourceOutUs (-1 end), startUs, gain, pan,
 *             fadeInUs, fadeInCurve, fadeOutUs, fadeOutCurve, speed,
 *             keepPitch, gainPointCount, muteCount,
 *             gainPointCount × (timeUs, gain), muteCount × (fromUs, toUs),
 *           per ducking: targetCount, triggerCount, amountDb, attackUs,
 *             releaseUs, targets…, triggers… (clip indices),
 *           per crossfade: from, to, durationUs, curve]
 * strings: clip ids (one per clip), then the source strings (clips that use
 * the same file share one). A file source's string is its identity
 * (`file:` + the FileSource as JSON); the platform appends `\n` and the path
 * it resolved `files[k]` to, at `strings[fileStringIndices[k]]`. The mixer
 * keys its decoded files on the identity, so a plan update reuses a file
 * even when the platform resolved it to a new temp copy.
 */
import type { FileSource } from '../fileio/types';
import { resolvePipelineAudioBufferId } from '../audiobuffer';
import { resolveOfflineVideoBufferId } from '../videobuffer';
import type { MixClip, MixFadeCurve, MixPlan } from './types';

export interface MixPlanWire {
  numbers: number[];
  strings: string[];
  files: FileSource[];
  fileStringIndices: number[];
}

const CURVES: Record<MixFadeCurve, number> = {
  linear: 0,
  equalPower: 1,
  sCurve: 2,
  exponential: 3,
};

function invalid(message: string): Error {
  return Object.assign(new Error(`AUDIO_MIX_INVALID_PLAN: ${message}`), {
    code: 'AUDIO_MIX_INVALID_PLAN',
  });
}

function wholeUs(v: unknown, what: string, min = 0): number {
  if (typeof v !== 'number' || !Number.isFinite(v) || v < min) {
    throw invalid(`${what} must be a finite number >= ${min}`);
  }
  return Math.round(v);
}

function finite(v: unknown, what: string, lo: number, hi: number): number {
  if (typeof v !== 'number' || !Number.isFinite(v) || v < lo || v > hi) {
    throw invalid(`${what} must be ${lo}..${hi}`);
  }
  return v;
}

/** A ducking ramp: whole µs, at most 60 s. */
function rampUs(v: unknown, what: string): number {
  return Math.round(finite(v, what, 0, 60_000_000));
}

function curve(c: unknown, what: string): number {
  if (c === undefined) return CURVES.linear;
  const v = CURVES[c as MixFadeCurve];
  if (v === undefined) {
    throw invalid(
      `${what} must be 'linear', 'equalPower', 'sCurve' or 'exponential'`
    );
  }
  return v;
}

/** JSON with sorted keys: the same FileSource always gives the same identity. */
function stableJson(v: unknown): string {
  if (v === null || typeof v !== 'object') return JSON.stringify(v);
  if (Array.isArray(v)) return `[${v.map(stableJson).join(',')}]`;
  const o = v as Record<string, unknown>;
  return `{${Object.keys(o)
    .filter((k) => o[k] !== undefined)
    .sort()
    .map((k) => `${JSON.stringify(k)}:${stableJson(o[k])}`)
    .join(',')}}`;
}

function source(
  clip: MixClip,
  at: string
): { kind: number; ref: string; track: number; file?: FileSource } {
  const s = clip.source as Record<string, unknown> | undefined;
  if (!s || typeof s !== 'object') throw invalid(`${at}.source is missing`);
  if ('file' in s) {
    if (!s.file || typeof s.file !== 'object') {
      throw invalid(`${at}.source.file must be a FileSource`);
    }
    return {
      kind: 1,
      ref: `file:${stableJson(s.file)}`,
      track: 0,
      file: s.file as FileSource,
    };
  }
  if ('buffer' in s) {
    const id = resolvePipelineAudioBufferId(s.buffer as never);
    if (!id.startsWith('off_')) {
      throw invalid(`${at}.source.buffer must be an offline AudioBuffer`);
    }
    return { kind: 0, ref: id, track: 0 };
  }
  if ('video' in s) {
    const id = resolveOfflineVideoBufferId(s.video as never);
    const track = s.track ?? 0;
    if (track !== 0) throw invalid(`${at}.source.track must be 0`);
    return { kind: 2, ref: id, track: 0 };
  }
  throw invalid(`${at}.source needs file, buffer or video`);
}

/** Checks `plan` and turns it into the bridge's wire arrays. */
export function encodeMixPlan(plan: MixPlan): MixPlanWire {
  if (!plan || typeof plan !== 'object' || !Array.isArray(plan.clips)) {
    throw invalid('plan.clips must be an array');
  }
  const sampleRate = plan.sampleRate ?? 48000;
  if (
    !Number.isInteger(sampleRate) ||
    sampleRate < 8000 ||
    sampleRate > 192000
  ) {
    throw invalid('sampleRate must be an integer 8000..192000');
  }
  const channels = plan.channels ?? 2;
  if (channels !== 1 && channels !== 2)
    throw invalid('channels must be 1 or 2');
  const durationUs =
    plan.durationUs === undefined
      ? -1
      : wholeUs(plan.durationUs, 'durationUs', 1);
  const ducking = plan.ducking ?? [];
  const crossfades = plan.crossfades ?? [];
  if (!Array.isArray(ducking)) throw invalid('ducking must be an array');
  if (!Array.isArray(crossfades)) throw invalid('crossfades must be an array');

  const index = new Map<string, number>();
  plan.clips.forEach((c, i) => {
    if (!c || typeof c.id !== 'string' || c.id.length === 0) {
      throw invalid(`clips[${i}].id must be a non-empty string`);
    }
    if (index.has(c.id))
      throw invalid(`clips[${i}].id '${c.id}' is used twice`);
    index.set(c.id, i);
  });
  const clipIndex = (id: unknown, what: string): number => {
    const i = typeof id === 'string' ? index.get(id) : undefined;
    if (i === undefined) throw invalid(`${what}: no clip '${String(id)}'`);
    return i;
  };

  const numbers: number[] = [
    1,
    sampleRate,
    channels,
    durationUs,
    plan.clips.length,
    ducking.length,
    crossfades.length,
  ];
  const strings: string[] = plan.clips.map((c) => c.id);
  const files: FileSource[] = [];
  const fileStringIndices: number[] = [];
  const fileIndex = new Map<string, number>();

  plan.clips.forEach((c, i) => {
    const at = `clips[${i}] ('${c.id}')`;
    const src = source(c, at);
    let stringIndex = strings.length;
    if (src.file) {
      const known = fileIndex.get(src.ref);
      if (known !== undefined) {
        stringIndex = known;
      } else {
        fileIndex.set(src.ref, stringIndex);
        strings.push(src.ref);
        files.push(src.file);
        fileStringIndices.push(stringIndex);
      }
    } else {
      strings.push(src.ref);
    }
    const sourceInUs = wholeUs(c.sourceInUs ?? 0, `${at}.sourceInUs`);
    const sourceOutUs =
      c.sourceOutUs === undefined
        ? -1
        : wholeUs(c.sourceOutUs, `${at}.sourceOutUs`);
    if (sourceOutUs >= 0 && sourceOutUs <= sourceInUs) {
      throw invalid(`${at}.sourceOutUs must be > sourceInUs`);
    }
    const startUs = wholeUs(c.startUs, `${at}.startUs`);
    const gain = finite(c.gain ?? 1, `${at}.gain`, 0, 16);
    const pan = finite(c.pan ?? 0, `${at}.pan`, -1, 1);
    const fadeInUs = c.fadeIn
      ? wholeUs(c.fadeIn.durationUs, `${at}.fadeIn.durationUs`)
      : 0;
    const fadeOutUs = c.fadeOut
      ? wholeUs(c.fadeOut.durationUs, `${at}.fadeOut.durationUs`)
      : 0;
    const speed = finite(c.speed ?? 1, `${at}.speed`, 0.25, 4);
    const points = c.gainPoints ?? [];
    const mutes = c.muteRanges ?? [];
    if (!Array.isArray(points))
      throw invalid(`${at}.gainPoints must be an array`);
    if (!Array.isArray(mutes))
      throw invalid(`${at}.muteRanges must be an array`);
    numbers.push(
      src.kind,
      stringIndex,
      src.track,
      sourceInUs,
      sourceOutUs,
      startUs,
      gain,
      pan,
      fadeInUs,
      curve(c.fadeIn?.curve, `${at}.fadeIn.curve`),
      fadeOutUs,
      curve(c.fadeOut?.curve, `${at}.fadeOut.curve`),
      speed,
      c.keepPitch === false ? 0 : 1,
      points.length,
      mutes.length
    );
    let lastT = -Infinity;
    points.forEach((p, k) => {
      const t = wholeUs(p?.timeUs, `${at}.gainPoints[${k}].timeUs`);
      if (t < lastT) throw invalid(`${at}.gainPoints must be in time order`);
      lastT = t;
      numbers.push(t, finite(p.gain, `${at}.gainPoints[${k}].gain`, 0, 16));
    });
    mutes.forEach((m, k) => {
      const a = wholeUs(m?.fromUs, `${at}.muteRanges[${k}].fromUs`);
      const b = wholeUs(m?.toUs, `${at}.muteRanges[${k}].toUs`);
      if (b <= a) throw invalid(`${at}.muteRanges[${k}] needs fromUs < toUs`);
      numbers.push(a, b);
    });
  });

  ducking.forEach((d, k) => {
    const at = `ducking[${k}]`;
    if (!Array.isArray(d?.targets) || !Array.isArray(d?.triggers)) {
      throw invalid(`${at} needs targets and triggers (clip ids)`);
    }
    if (d.targets.length === 0 || d.triggers.length === 0) {
      throw invalid(`${at} needs at least one target and one trigger`);
    }
    const targets = d.targets.map((id) => clipIndex(id, `${at}.targets`));
    const triggers = d.triggers.map((id) => clipIndex(id, `${at}.triggers`));
    if (targets.some((t) => triggers.includes(t))) {
      throw invalid(`${at}: a clip cannot duck itself`);
    }
    numbers.push(
      targets.length,
      triggers.length,
      finite(d.amountDb ?? -12, `${at}.amountDb`, -120, 0),
      rampUs(d.attackUs ?? 50_000, `${at}.attackUs`),
      rampUs(d.releaseUs ?? 300_000, `${at}.releaseUs`),
      ...targets,
      ...triggers
    );
  });

  crossfades.forEach((x, k) => {
    const at = `crossfades[${k}]`;
    const from = clipIndex(x?.from, `${at}.from`);
    const to = clipIndex(x?.to, `${at}.to`);
    if (from === to) throw invalid(`${at}: from and to are the same clip`);
    const c = x.curve ?? 'equalPower';
    if (c !== 'equalPower' && c !== 'linear') {
      throw invalid(`${at}.curve must be 'equalPower' or 'linear'`);
    }
    numbers.push(
      from,
      to,
      wholeUs(x.durationUs, `${at}.durationUs`, 1),
      CURVES[c]
    );
  });

  return { numbers, strings, files, fileStringIndices };
}
